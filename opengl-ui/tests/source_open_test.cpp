// ProsperoTV - A source's list is read on a job, and nothing lands on the wrong source meanwhile.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "io_vfs.hpp"
#include "large_list.hpp"
#include "list_shown.hpp"
#include "ui_thread_check.hpp"
#include "iptv_store.h"
#include "iptv_xtream.h"
#include "tv/guide_sheet.hpp"
#include "tv/library_sheet.hpp"
#include "tv/model.hpp"
#include "tv/recording.hpp"
#include "tv/source_check.hpp"
#include "tv/status_text.hpp"
#include "tv/vod.hpp"
#include "tv/vod_screen.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <map>
#include <string>
#include <thread>
#include <time.h>
#include <vector>

namespace
{
constexpr std::int64_t kA = 3, kB = 6, kC = 7;

using ptv::jobs::JobClass;
// Stands in for any job: it stays in run() until told or shut down, whatever its owner wants.
struct Stubborn final : ptv::jobs::Job
{
    Stubborn(JobClass job_class, bool leaves, bool saves)
        : Job(job_class), leaves(leaves), saves(saves)
    {
    }
    const bool leaves, saves;
    std::atomic<bool> there{false}, done{false};
    void run() override
    {
        if (leaves)
            leave_network();
        if (saves)
            (void)begin_save();
        there.store(true);
        while (!done.load() && !interrupted())
            std::this_thread::yield();
    }
};

class SourceOpen : public UiThreadChecked
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-open-XXXXXX";
        dir = mkdtemp(pattern);
        host::set_network(true, "");
        host::set_unix_time(now);
        ptv::Library library;
        ASSERT_TRUE(library.open(file()));
        for (const auto row : {kA, kB, kC})
        {
            const auto login = account(row);
            ptv::SavedSource source{row,
                                    2,
                                    "Source " + letter(row),
                                    login.server_url,
                                    login.username,
                                    login.password,
                                    {},
                                    ptv::RefreshSchedule::manual};
            ASSERT_TRUE(library.save_source(&source));
            save_list(row);
        }
        ASSERT_TRUE(library.select_source(kA));
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir);
    }
    static std::string letter(std::int64_t row)
    {
        return row == kA ? "A" : row == kB ? "B" : "C";
    }
    static iptv::XtreamCredentials account(std::int64_t row)
    {
        return {"https://server-" + std::to_string(row) + ".invalid", "user", "pass"};
    }
    static std::uint64_t fingerprint(std::int64_t row)
    {
        return iptv::XtreamSourceId(account(row));
    }
    std::string file() const
    {
        return dir + "/prosperotv-library.sqlite3";
    }
    std::string list_file(std::int64_t row) const
    {
        return ptv::SourcePaths::of(dir, row, iptv::SourceKind::Xtream).catalog;
    }
    // Two channels in one category that every source has.
    void save_list(std::int64_t row)
    {
        std::string text = "#EXTM3U\n";
        for (const char *name : {"one", "two"})
            text += "#EXTINF:-1 group-title=\"Shared\"," + letter(row) + " " + name +
                    "\nhttps://server-" + std::to_string(row) + ".invalid/" + name + ".ts\n";
        ASSERT_EQ(iptv::SaveCatalog(list_file(row), iptv::ParseExtendedM3u(text, fingerprint(row))),
                  iptv::StoreStatus::ok);
    }
    static bool poll_until(ptv::Model &model, const std::function<bool()> &done)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < until)
        {
            model.poll();
            if (done())
                return true;
            std::this_thread::yield();
        }
        return false;
    }
    static void polls(ptv::Model &model)
    {
        for (int i = 0; i < 20; ++i)
            model.poll();
    }
    static bool settled(ptv::Model &model)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < until)
        {
            if (model.settle())
                return true;
            std::this_thread::yield();
        }
        return false;
    }
    static bool idle(const ptv::Model &model)
    {
        return !model.refreshing() && !model.guide_refreshing() && !model.reading();
    }
    // A on screen, and B's list held on its way.
    unsigned choose_b(ptv::Model &model)
    {
        EXPECT_TRUE(opened(model));
        EXPECT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto held = host::hold({"ptv-open", "read.open"});
        model.use_saved_source(kB);
        EXPECT_TRUE(poll_until(model, [&] { return host::held(held); }));
        return held;
    }
    // The provider answers A's update with this many channels.
    void reply(unsigned channels)
    {
        std::string rows, url;
        for (unsigned i = 0; i < channels; ++i)
            rows += std::string(i ? "," : "") + "{\"stream_id\":" + std::to_string(i + 1) +
                    ",\"name\":\"New " + std::to_string(i) + "\"}";
        for (const auto &[action, body] :
             std::map<std::string, std::string>{{"", R"({"user_info":{"auth":1}})"},
                                                {"get_live_categories", "[]"},
                                                {"get_live_streams", "[" + rows + "]"}})
        {
            ASSERT_TRUE(iptv::BuildXtreamApiUrl(account(kA), action, &url));
            const auto path = dir + "/reply" + action;
            std::ofstream(path) << body;
            host::set_network_response(url, path);
        }
    }
    // Started since reset().
    static unsigned threads(const std::string &name)
    {
        const auto started = host::started_threads();
        return static_cast<unsigned>(std::count_if(started.begin(), started.end(),
                                                   [&](const auto &thread)
                                                   { return thread.name == name; }));
    }
    // `begin` starts an open whose every read is cut short; a download finds nothing either.
    void give_up(ptv::Model &model, const std::function<void()> &begin)
    {
        for (int i = 0; i < 4; ++i)
        {
            const auto held = host::hold({"ptv-open", "read.open"});
            if (i == 0)
                begin();
            ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << i;
            model.jobs().interrupt();
            host::release(held);
        }
        ASSERT_TRUE(list_shown(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    }
    // The source shown is renamed: its list is read again.
    static void rename_a(ptv::Model &model)
    {
        std::string output;
        ASSERT_EQ(
            model.remote_sources(
                R"({"operation":"save","id":3,"kind":2,"name":"Renamed A","url":"https://server-3.invalid","username":"user","schedule":2})",
                output),
            200)
            << output;
    }
    // A's account form, begun before an update: no edit begins while one runs or waits.
    static void begin_edit(ptv::Model &model)
    {
        model.edit_saved_source(kA);
        model.poll();
        host::KeyboardPrompt prompt;
        ASSERT_TRUE(host::keyboard_prompt(&prompt));
    }
    // Finished with the same account: its list is read again.
    static void finish_edit(ptv::Model &model)
    {
        const auto login = account(kA);
        for (const auto &text : {login.server_url, login.username, login.password})
        {
            host::KeyboardPrompt prompt;
            ASSERT_TRUE(poll_until(model, [&] { return host::keyboard_prompt(&prompt); }));
            host::set_keyboard_text(text);
            model.poll();
        }
        ASSERT_EQ(model.saved_source(kA)->fingerprint, fingerprint(kA));
    }
    std::string history() const
    {
        return dir + "/prosperotv-playback-history.sqlite3";
    }
    // A's films and shows, this many titles each, as their download would leave them.
    void save_films(unsigned titles)
    {
        const ptv::jobs::AllowBlocking test("test");
        iptv::Catalog films;
        films.source_id = fingerprint(kA);
        for (unsigned i = 0; i < titles; ++i)
        {
            iptv::Channel film;
            film.id = "film-" + std::to_string(i);
            film.source_id = films.source_id;
            film.name = "Film " + std::to_string(i);
            film.url = "https://server-3.invalid/film-" + std::to_string(i) + ".mp4";
            film.group_title = "Films";
            film.media_kind = iptv::MediaKind::movie;
            ASSERT_TRUE(films.Add(film));
        }
        for (const auto kind : {ptv::VodKind::movies, ptv::VodKind::series})
            ASSERT_TRUE(ptv::save_vod_list(ptv::vod_cache_file(list_file(kA), kind), films, {},
                                           ptv::vod_summary(films, now)));
    }
    static std::string first_name(const ptv::Model &model)
    {
        return model.channel_count() ? std::string(model.channel(0).name) : std::string();
    }
    std::string dir;
    const std::uint64_t now = 1800000000;
};

TEST_F(SourceOpen, TheOldListStaysUntilTheNewOneIsIn)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    polls(model);
    EXPECT_TRUE(model.opening());
    EXPECT_EQ(model.selected_source_id(), kA);
    EXPECT_EQ(model.chosen_source_id(), kB);
    EXPECT_EQ(first_name(model), "A one");
    EXPECT_FALSE(model.catalog_failed());
    EXPECT_FALSE(model.refreshing());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_EQ(first_name(model), "B one");
    EXPECT_FALSE(model.refreshing()); // a manual schedule: its saved list is enough
    model.close();
}

TEST_F(SourceOpen, EveryActionMeanwhileIsForTheSourceShown)
{
    std::string id;
    {
        ptv::Model model(dir);
        const auto held = choose_b(model);
        id = model.channel(0).id;
        ptv::PlayRequest request;
        ASSERT_TRUE(model.play(0));
        ASSERT_TRUE(model.take_play_request(&request));
        EXPECT_EQ(request.library_source, kA);
        EXPECT_EQ(request.source_id, fingerprint(kA));
        ASSERT_FALSE(request.urls.empty());
        EXPECT_NE(request.urls.front().find("server-3.invalid"), std::string::npos);
        // From the phone page as well.
        std::string output;
        const auto page = model.remote_browse_view().source;
        const auto play =
            "{\"operation\":\"play\",\"source\":\"" + page + "\",\"channel\":\"" + id + "\"}";
        ASSERT_EQ(model.remote_browse(play, output), 200) << output;
        ASSERT_TRUE(model.take_play_request(&request));
        EXPECT_EQ(request.library_source, kA);
        ASSERT_TRUE(model.rename_channel(id, "Renamed"));
        ASSERT_TRUE(model.hide_channel(model.channel(1).id, true));
        const auto start = static_cast<std::int64_t>(now) + 600;
        ASSERT_TRUE(model.schedule_programme(0, {start, start + 600, "Programme", {}, {}}, false));
        ASSERT_EQ(model.programme_jobs().size(), 1u);
        EXPECT_EQ(model.programme_jobs()[0].source, kA);
        ASSERT_TRUE(model.hide_category("Shared", true));
        EXPECT_TRUE(model.category_hidden("Shared"));
        host::release(held);
        ASSERT_TRUE(list_shown(model));
        ASSERT_EQ(model.selected_source_id(), kB);
        // The page loaded before the swap is stale, and a watch that began on A stays A's.
        EXPECT_EQ(model.remote_browse(play, output), 409);
        EXPECT_FALSE(model.take_play_request(&request));
        model.report_watch(kA, id);
        EXPECT_EQ(model.visible_count(), 2u);
        EXPECT_FALSE(model.category_hidden("Shared"));
        model.close();
    }
    const ptv::jobs::AllowBlocking test("test"); // read here on purpose
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.channel_names(fingerprint(kA)).size(), 1u);
    EXPECT_EQ(library.hidden_channels(fingerprint(kA)).size(), 1u);
    EXPECT_TRUE(library.channel_names(fingerprint(kB)).empty());
    EXPECT_TRUE(library.hidden_channels(fingerprint(kB)).empty());
    EXPECT_EQ(library.hidden_categories(fingerprint(kA)).size(), 1u);
    EXPECT_TRUE(library.hidden_categories(fingerprint(kB)).empty());
    EXPECT_EQ(library.last_channel(), (std::pair<std::int64_t, std::string>{kA, id}));
    EXPECT_EQ(library.selected_source(), kB);
    iptv::Catalog list;
    ASSERT_EQ(iptv::LoadCatalog(list_file(kA), &list), iptv::StoreStatus::ok);
    EXPECT_EQ(library.channel_history(kA, list)[0].watches, 1);
}

// Another account on the same row: what is asked of the guide sheet was of the old one's.
TEST_F(SourceOpen, TheGuideSheetClosesWhenItsRowGetsAnotherAccount)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::GuideSheet guide(shared);
    hui::ui::Feedback feedback;
    guide.open(model.channel(0).id, feedback);
    guide.update();
    ASSERT_TRUE(guide.is_open());
    std::string output;
    ASSERT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":3,"kind":2,"name":"Source A","url":"https://server-3.invalid","username":"other","password":"secret","schedule":2})",
            output),
        200)
        << output;
    ASSERT_NE(model.saved_source(kA)->fingerprint, fingerprint(kA));
    ASSERT_EQ(model.selected_source_id(), kA);
    guide.update();
    EXPECT_FALSE(guide.is_open());
    model.close();
}

// What was opened on A is not confirmed on B.
TEST_F(SourceOpen, SheetsCloseWithTheSourceTheyWereOpenedOn)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::GuideSheet guide(shared);
    ptv::LibrarySheet library(shared);
    hui::ui::Feedback feedback;
    guide.open(model.channel(0).id, feedback);
    library.open(false, {}, feedback);
    polls(model);
    guide.update();
    library.update(0.016f);
    EXPECT_TRUE(guide.is_open());
    EXPECT_TRUE(library.is_open());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    hui::InputFrame confirm;
    confirm.pressed = hui::action_bit(hui::Action::confirm);
    guide.handle(confirm, feedback);
    library.handle(confirm, feedback);
    EXPECT_FALSE(guide.is_open());
    EXPECT_FALSE(library.is_open());
    EXPECT_TRUE(model.programme_jobs().empty());
    EXPECT_FALSE(model.category_hidden("Shared"));
    model.close();
}

TEST_F(SourceOpen, NothingRunsBeforeTheFirstListIsIn)
{
    std::string id;
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(file()));
        iptv::Catalog list;
        ASSERT_EQ(iptv::LoadCatalog(list_file(kA), &list), iptv::StoreStatus::ok);
        id = list[0].id;
        ASSERT_TRUE(library.remember_channel(kA, id));
    }
    const int fetches = host::fetch_count();
    const auto held = host::hold({"ptv-open", "read.open"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    polls(model);
    ptv::PlayRequest request;
    model.resume_last(true);
    EXPECT_FALSE(model.take_play_request(&request));
    EXPECT_TRUE(model.opening());
    EXPECT_FALSE(model.has_catalog());
    EXPECT_FALSE(model.catalog_failed());
    EXPECT_FALSE(model.refreshing());
    EXPECT_EQ(host::fetch_count(), fetches);
    EXPECT_EQ(model.status(), ptv::status_text(ptv::ModelStatus::loading));
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_FALSE(model.refreshing());
    model.resume_last(true); // still armed
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_id, id);
    model.close();
}

// Back from playback, what it found out is read on a job: a channel that failed is not resumed.
TEST_F(SourceOpen, ResumingWaitsForWhatPlaybackFoundOut)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(0));
    ASSERT_TRUE(model.take_play_request(&request));
    model.close();
    {
        const ptv::jobs::AllowBlocking test("test"); // the player's write
        ASSERT_EQ(iptv::RecordPlaybackResult(dir + "/prosperotv-playback-history.sqlite3",
                                             request.source_id, request.channel_id, false, -1),
                  iptv::StoreStatus::ok);
    }
    const auto results = host::hold({"ptv-results", "read.open"});
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(results); }));
    model.resume_last(true);
    EXPECT_FALSE(model.take_play_request(&request));
    host::release(results);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.resume_last(true);
    EXPECT_FALSE(model.take_play_request(&request));
    model.close();
}

// What playback found out on A shows although B is still on its way.
TEST_F(SourceOpen, PlaybackResultsOfTheShownListComeInDuringAnOpen)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(0));
    ASSERT_TRUE(model.take_play_request(&request));
    model.close();
    host::release(held);
    ASSERT_TRUE(settled(model));
    {
        const ptv::jobs::AllowBlocking test("test");
        ASSERT_EQ(iptv::RecordPlaybackResult(dir + "/prosperotv-playback-history.sqlite3",
                                             request.source_id, request.channel_id, false, -1),
                  iptv::StoreStatus::ok);
    }
    const auto again = host::hold({"ptv-open", "read.open"});
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(again); }));
    EXPECT_TRUE(poll_until(
        model, [&] { return model.channel(0).playback_status == iptv::PlaybackStatus::failed; }))
        << "while B opens";
    EXPECT_EQ(model.selected_source_id(), kA);
    model.use_saved_source(kA);
    host::release(again);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    polls(model);
    ASSERT_EQ(first_name(model), "A one");
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::failed) << "back on A";
    model.resume_last(true);
    EXPECT_FALSE(model.take_play_request(&request)) << "a failed channel is resumed";
    model.close();
}

// The same with nothing on its way.
TEST_F(SourceOpen, PlaybackResultsComeInAtTheNextOpen)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(0));
    ASSERT_TRUE(model.take_play_request(&request));
    model.close();
    {
        const ptv::jobs::AllowBlocking test("test");
        ASSERT_EQ(iptv::RecordPlaybackResult(dir + "/prosperotv-playback-history.sqlite3",
                                             request.source_id, request.channel_id, false, -1),
                  iptv::StoreStatus::ok);
    }
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::failed);
    model.close();
}

// Saved as the menu closed, and read although another source was chosen meanwhile.
TEST_F(SourceOpen, ANewerListOfTheShownSourceIsNotForgotten)
{
    for (const bool detour : {false, true})
    {
        SCOPED_TRACE(detour);
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        model.use_saved_source(kA);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto before = model.channel_count();
        const unsigned wanted = before + 3;
        reply(wanted);
        const auto ending = host::hold({"iptv-catalog", "end"});
        model.refresh();
        ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
        model.close();
        host::release(ending);
        ASSERT_TRUE(settled(model));
        const auto reading = host::hold({"ptv-open", "read.open"});
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(poll_until(model, [&] { return host::held(reading); }));
        EXPECT_EQ(model.channel_count(), before);
        if (detour)
        {
            model.use_saved_source(kB);
            model.use_saved_source(kA);
        }
        host::release(reading);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        ASSERT_EQ(model.selected_source_id(), kA);
        EXPECT_EQ(model.channel_count(), wanted);
        model.close();
        ASSERT_TRUE(opened(model));
        EXPECT_EQ(model.channel_count(), wanted) << "at the next open too";
        model.close();
        ASSERT_TRUE(settled(model));
    }
}

// The menu is open again before that save has ended: the list stands until its source is chosen.
TEST_F(SourceOpen, AListSavedAfterTheMenuOpenedIsReadWhenItsSourceIsChosen)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    reply(5);
    const auto ending = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    model.close();
    ASSERT_TRUE(model.open());
    host::release(ending);
    ASSERT_TRUE(settled(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel_count(), 2u);
    model.use_saved_source(kA);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(model.channel_count(), 5u);
    model.close();
}

// Given up on, it is read at the next open; what is on screen stays meanwhile.
TEST_F(SourceOpen, ANewerListThatCouldNotBeReadIsStillOwed)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    reply(5);
    const auto ending = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    model.close();
    host::release(ending);
    ASSERT_TRUE(settled(model));
    for (int i = 0; i < 4; ++i)
    {
        const auto held = host::hold({"ptv-open", "read.open"});
        if (i == 0)
        {
            ASSERT_TRUE(model.open());
        }
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << i;
        model.jobs().interrupt();
        host::release(held);
    }
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(model.channel_count(), 2u);
    EXPECT_EQ(first_name(model), "A one");
    model.close();
    ASSERT_TRUE(settled(model));
    ASSERT_TRUE(opened(model));
    EXPECT_EQ(model.channel_count(), 5u);
    model.close();
}

// A film title typed for A is not searched on B.
TEST_F(SourceOpen, AnOnDemandSearchTypedForTheOldSourceIsDropped)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    ASSERT_TRUE(model.ask_vod_query());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    host::set_keyboard_text("Film of A");
    model.poll();
    EXPECT_EQ(model.view.vod_query, "");
    model.close();
}

// Nothing of B shows, not for one poll.
TEST_F(SourceOpen, KidsModeDuringAnOpenHidesTheNewListFromItsFirstFrame)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    model.poll();
    host::set_keyboard_text("123456");
    model.poll();
    host::set_keyboard_text("123456");
    model.poll();
    model.parental_action(ptv::Model::ParentalAction::unlock);
    model.poll();
    host::set_keyboard_text("123456");
    model.poll();
    model.parental_action(ptv::Model::ParentalAction::kids);
    EXPECT_TRUE(model.parental().kids_only());
    EXPECT_EQ(model.visible_count(), 0u);
    host::release(held);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               EXPECT_EQ(model.visible_count(), 0u);
                               return !model.opening();
                           }));
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_FALSE(model.play(0));
    model.close();
}

// Names given on a source are there when it is opened again.
TEST_F(SourceOpen, RenamesAreShownAfterASwitch)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_TRUE(model.rename_channel(model.channel(0).id, "Renamed"));
    EXPECT_EQ(first_name(model), "Renamed");
    model.use_saved_source(kB);
    ASSERT_TRUE(list_shown(model));
    model.use_saved_source(kA);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(first_name(model), "Renamed");
    model.close();
}

// B and C in turn, before either is in.
TEST_F(SourceOpen, ChoosingBackAndForthShowsTheLastChoiceAlone)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    model.use_saved_source(kC);
    model.use_saved_source(kB);
    model.use_saved_source(kC);
    model.use_saved_source(kB);
    host::release(held);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               EXPECT_NE(model.selected_source_id(), kC);
                               return !model.opening();
                           }));
    EXPECT_EQ(first_name(model), "B one");
    model.close();
}

TEST_F(SourceOpen, ShutdownAtEveryCheckpoint)
{
    for (const char *point : {"start", "read.open", "end"})
        for (const char *job : {"ptv-open", "ptv-results"})
        {
            SCOPED_TRACE(std::string(job) + " " + point);
            ptv::Model model(dir);
            ASSERT_TRUE(opened(model));
            ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
            const auto held = host::hold({job, point, 0, 0, true});
            if (std::string(job) == "ptv-open")
                model.use_saved_source(model.selected_source_id() == kB ? kC : kB);
            else
            {
                model.close();
                ASSERT_TRUE(model.open());
            }
            ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
            model.close();
            model.shutdown();
            host::release(held);
        }
}

// Due as the app starts: the channel is looked up in the file its list is being read from.
class SourceOpenRecording : public SourceOpen
{
  protected:
    void SetUp() override
    {
        SourceOpen::SetUp();
        const auto drive = dir + "/mnt/usb0";
        std::filesystem::create_directories(drive);
        std::ofstream(dir + "/stream.ts") << std::string(188 * 400, 'G');
        host::set_network(true, dir + "/stream.ts");
        const ptv::jobs::AllowBlocking test("test");
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        iptv::Catalog list;
        ASSERT_EQ(iptv::LoadCatalog(list_file(kA), &list), iptv::StoreStatus::ok);
        ptv::ProgrammeJob job;
        job.source = kA;
        job.channel = list[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 60;
        job.end = job.start + 3600;
        job.recording = true;
        job.drive = drive;
        ASSERT_TRUE(jobs.save(job));
    }
    // Its time has come, and its list is held on its way.
    unsigned due(ptv::Model &model)
    {
        model.set_usb_root(dir + "/mnt");
        recording_ = host::hold({"iptv-record", "start"}); // seen while it runs
        const auto held = host::hold({"ptv-open", "read.open"});
        EXPECT_TRUE(model.open());
        EXPECT_TRUE(poll_until(model, [&] { return host::held(held); }));
        host::set_unix_time(now + 61);
        return held;
    }
    static int state(const ptv::Model &model)
    {
        const auto jobs = model.programme_jobs();
        return jobs.size() == 1 ? jobs[0].state : -1;
    }
    // B was shown and C chosen as the player took over: C opens once the menu is back.
    void playing_with_c_pending(ptv::Model &model)
    {
        model.set_usb_root(dir + "/mnt");
        ASSERT_TRUE(opened(model));
        model.use_saved_source(kB);
        ASSERT_TRUE(list_shown(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto held = host::hold({"ptv-open", "read.open"});
        model.use_saved_source(kC);
        model.close();
        host::release(held);
        ASSERT_TRUE(settled(model));
        ASSERT_TRUE(model.opening());
        ASSERT_EQ(threads("ptv-programmes"), 0u);
    }
    // The player's one call, and all it started ended, but for a recording.
    void in_playback(ptv::Model &model, std::uint64_t second)
    {
        host::set_unix_time(now + second);
        model.poll_programme_jobs();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!model.recording() && model.job_stats().alive != 0 &&
               std::chrono::steady_clock::now() < until)
        {
            model.poll_programme_jobs();
            std::this_thread::yield();
        }
        model.poll_programme_jobs();
    }
    void expect_recording(ptv::Model &model)
    {
        std::uint64_t clock = now + 70;
        EXPECT_TRUE(poll_until(model,
                               [&]
                               {
                                   host::set_unix_time(clock = std::min(clock + 1, now + 600));
                                   return model.recording() && host::held(recording_);
                               }));
        EXPECT_EQ(state(model), 1);
        EXPECT_TRUE(model.recording_from(kA));
        host::release_workers();
        model.close();
        EXPECT_TRUE(settled(model));
    }
    unsigned recording_ = 0;
};

// The list being read for the screen is used: the file is not read a second time beside it.
TEST_F(SourceOpenRecording, ADueRecordingUsesTheListOnItsWay)
{
    ptv::Model model(dir);
    const auto held = due(model);
    for (std::uint64_t second = 62; second < 70; ++second)
    {
        host::set_unix_time(now + second);
        polls(model);
    }
    EXPECT_EQ(state(model), 0); // "The source changed" would be 3
    EXPECT_TRUE(model.opening());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    expect_recording(model);
    EXPECT_EQ(threads("ptv-programmes"), 0u);
}

// Memory or the drive fails a read or two: that ends no recording. Every time, it does.
TEST_F(SourceOpenRecording, ALookupThatFailsIsAskedAgain)
{
    for (const unsigned failures : {2u, 99u})
        for (const int error : {SQLITE_NOMEM, SQLITE_IOERR})
        {
            SCOPED_TRACE(testing::Message() << failures << " times, error " << error);
            std::filesystem::remove_all(dir);
            SetUp();
            ASSERT_FALSE(HasFatalFailure());
            io_vfs::Refusing refusing;
            ptv::Model model(dir);
            ASSERT_NO_FATAL_FAILURE(playing_with_c_pending(model));
            recording_ = host::hold({"iptv-record", "start"});
            std::atomic<unsigned> asked{0};
            io_vfs::Refusing::on_open = [&, file = list_file(kA)](const std::string &name)
            { return name == file && ++asked <= failures ? error : SQLITE_OK; };
            for (std::uint64_t second = 61; second < 361 && state(model) == 0; ++second)
                in_playback(model, second);
            EXPECT_EQ(threads("ptv-programmes"), 3u);
            EXPECT_EQ(state(model), failures == 2 ? 1 : 3);
            if (failures != 2)
            {
                EXPECT_EQ(model.programme_jobs()[0].result, "The source cache is unavailable");
            }
            host::release_workers();
            model.close();
            EXPECT_TRUE(settled(model));
        }
}

// The file is between a save's renames: the lookup waits for its turn.
TEST_F(SourceOpenRecording, ALookupWaitsForItsFilesTurn)
{
    ptv::Model model(dir);
    ASSERT_NO_FATAL_FAILURE(playing_with_c_pending(model));
    recording_ = host::hold({"iptv-record", "start"});
    const auto file = list_file(kA);
    ASSERT_TRUE(model.cache_gate().try_acquire(file));
    std::filesystem::rename(file, file + ".aside");
    std::uint64_t second = 61;
    for (; second < 80 && threads("ptv-programmes") == 0; ++second)
    {
        host::set_unix_time(now + second);
        for (int i = 0; i < 1000 && threads("ptv-programmes") == 0; ++i)
        {
            model.poll_programme_jobs();
            std::this_thread::yield();
        }
    }
    for (const auto until = second + 10; second < until; ++second)
    {
        host::set_unix_time(now + second);
        for (int i = 0; i < 20; ++i)
            model.poll_programme_jobs();
    }
    EXPECT_EQ(threads("ptv-programmes"), 1u); // still that one
    EXPECT_EQ(state(model), 0);
    std::filesystem::rename(file + ".aside", file);
    model.cache_gate().release(file);
    for (; second < 361 && state(model) == 0; ++second)
        in_playback(model, second);
    EXPECT_EQ(state(model), 1);
    EXPECT_EQ(threads("ptv-programmes"), 1u);
    host::release_workers();
    model.close();
    EXPECT_TRUE(settled(model));
}

// A missing or damaged list is said at once, also in playback with another source still to open.
TEST_F(SourceOpenRecording, ALostListEndsItsRecordingAtOnce)
{
    for (const bool damaged : {false, true})
    {
        SCOPED_TRACE(damaged);
        if (damaged)
        {
            std::filesystem::remove_all(dir);
            SetUp();
            ASSERT_FALSE(HasFatalFailure());
        }
        ptv::Model model(dir);
        ASSERT_NO_FATAL_FAILURE(playing_with_c_pending(model));
        std::filesystem::remove(list_file(kA));
        if (damaged)
            std::ofstream(list_file(kA)) << std::string(20000, 'x');
        for (std::uint64_t second = 61; second < 361 && state(model) == 0; ++second)
            in_playback(model, second);
        EXPECT_EQ(state(model), 3);
        EXPECT_EQ(model.programme_jobs()[0].result, "The source cache is unavailable");
        EXPECT_EQ(threads("ptv-programmes"), 1u);
        EXPECT_TRUE(model.opening());
        model.close();
    }
}

// A lookup cut short says nothing about the list: it is asked again.
TEST_F(SourceOpenRecording, ALookupCutShortIsAskedAgain)
{
    ptv::Model model(dir);
    ASSERT_NO_FATAL_FAILURE(playing_with_c_pending(model));
    recording_ = host::hold({"iptv-record", "start"});
    const auto lookup = host::hold({"ptv-programmes", "read.open"});
    std::uint64_t second = 61;
    for (; second < 80 && !host::held(lookup); ++second)
    {
        host::set_unix_time(now + second);
        for (int i = 0; i < 1000 && !host::held(lookup); ++i)
        {
            model.poll_programme_jobs();
            std::this_thread::yield();
        }
    }
    ASSERT_TRUE(host::held(lookup));
    model.jobs().interrupt();
    host::release(lookup);
    for (; second < 361 && state(model) == 0; ++second)
        in_playback(model, second);
    EXPECT_EQ(state(model), 1);
    EXPECT_EQ(threads("ptv-programmes"), 2u);
    host::release_workers();
    model.close();
    EXPECT_TRUE(settled(model));
}

// Its source is on screen without a list, given up on: the file still has the channel.
TEST_F(SourceOpenRecording, ARecordingOfASourceGivenUpOnIsLookedUpInItsFile)
{
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_NO_FATAL_FAILURE(give_up(model, [&] { ASSERT_TRUE(model.open()); }));
    ASSERT_EQ(model.selected_source_id(), kA);
    ASSERT_FALSE(model.has_catalog());
    recording_ = host::hold({"iptv-record", "start"});
    expect_recording(model);
}

TEST_F(SourceOpen, TheLatestChoiceIsTheOneShown)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    model.use_saved_source(kC);
    EXPECT_EQ(model.chosen_source_id(), kC);
    EXPECT_EQ(model.selected_source_id(), kA);
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(model.selected_source_id(), kC);
    EXPECT_EQ(first_name(model), "C one");
    model.close();
}

TEST_F(SourceOpen, ChoosingTheSourceShownAgainKeepsIt)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    model.use_saved_source(kA);
    EXPECT_FALSE(model.opening());
    EXPECT_EQ(model.chosen_source_id(), kA);
    host::release(held);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(first_name(model), "A one");
    model.close();
    ASSERT_TRUE(settled(model));
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.selected_source(), kA);
}

TEST_F(SourceOpen, PlaybackCutsAnOpenAndTheMenuAsksAgain)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    model.close();
    EXPECT_EQ(first_name(model), "A one"); // what the player was started from
    host::release(held);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(model.selected_source_id(), kA);
    ASSERT_TRUE(opened(model));
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_EQ(first_name(model), "B one");
    model.close();
}

TEST_F(SourceOpen, ShutdownDuringAnOpenWritesNothing)
{
    const auto written = std::filesystem::last_write_time(list_file(kB));
    {
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        const auto held = host::hold({"ptv-open", "read.open", 0, 0, true});
        model.use_saved_source(kB);
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
        model.close();
        model.shutdown();
    }
    EXPECT_EQ(std::filesystem::last_write_time(list_file(kB)), written);
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.selected_source(), kB); // chosen, so the next start opens it
}

TEST_F(SourceOpen, ASourceRemovedWhileItOpensIsNeverShown)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    ASSERT_TRUE(model.remove_source(kB));
    EXPECT_FALSE(model.opening());
    EXPECT_EQ(model.selected_source_id(), 1); // none, as when the source in use is removed
    EXPECT_FALSE(model.has_catalog());
    host::release(held);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.removing_files(); }));
    EXPECT_FALSE(model.has_catalog());
    EXPECT_FALSE(std::filesystem::exists(list_file(kB)));
    model.close();
}

TEST_F(SourceOpen, TheShownSourcesListGoesAtOnceWhenItIsRemoved)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    ASSERT_TRUE(model.remove_source(kA));
    EXPECT_TRUE(model.opening());
    EXPECT_FALSE(model.has_catalog());
    EXPECT_FALSE(model.catalog_failed());
    EXPECT_EQ(model.selected_source_id(), kB);
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(first_name(model), "B one");
    model.close();
}

TEST_F(SourceOpen, AnEditedAddressTakesTheOldListAwayAtOnce)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    std::string output;
    ASSERT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":3,"kind":2,"name":"Source A","url":"https://moved.invalid","username":"other","password":"pass","schedule":2})",
            output),
        200)
        << output;
    EXPECT_FALSE(model.has_catalog()); // another account's: its channels are not this one's
    EXPECT_FALSE(model.catalog_failed());
    ASSERT_TRUE(list_shown(model));
    EXPECT_FALSE(model.has_catalog()); // the saved list is the old account's too
    EXPECT_TRUE(model.refreshing());
    model.close();
}

TEST_F(SourceOpen, AnUpdateAskedForMeanwhileIsOfTheSourceChosen)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    const auto asked = host::requests().size();
    model.refresh();
    polls(model);
    EXPECT_TRUE(model.refreshing()); // owed
    EXPECT_FALSE(model.refresh_running());
    EXPECT_EQ(host::requests().size(), asked);
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_TRUE(model.refreshing());
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    const auto requests = host::requests();
    ASSERT_GT(requests.size(), asked);
    for (auto i = asked; i < requests.size(); ++i)
        EXPECT_EQ(requests[i].url.find("server-3.invalid"), std::string::npos) << requests[i].url;
    model.close();
}

// No list saved: read first, and only then downloaded.
TEST_F(SourceOpen, ASourceWithoutASavedListIsDownloadedOnceThatIsKnown)
{
    ASSERT_TRUE(std::filesystem::remove(list_file(kB)));
    ptv::Model model(dir);
    const auto held = choose_b(model);
    polls(model);
    EXPECT_EQ(first_name(model), "A one");
    EXPECT_FALSE(model.refreshing());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_FALSE(model.has_catalog());
    EXPECT_FALSE(model.catalog_failed());
    EXPECT_TRUE(model.refreshing());
    model.close();
}

// What an open waits for, and what it does not (Model::admit).
TEST_F(SourceOpen, OnlyAWholeChannelListOnItsWayHoldsAnOpenBack)
{
    enum class State
    {
        downloading,
        off_network, // reading or working on what it has
        saving,
    };
    struct Case
    {
        const char *name;
        JobClass job_class;
        State state;
        bool let_go, waits;
    };
    const Case cases[] = {
        {"a refresh", JobClass::channels, State::downloading, false, true},
        {"a refresh let go on a silent server", JobClass::channels, State::downloading, true,
         false},
        {"a refresh let go as it reads", JobClass::channels, State::off_network, true, true},
        {"a refresh let go as it saves", JobClass::channels, State::saving, true, true},
        {"another open", JobClass::source_open, State::off_network, false, true},
        {"another open let go", JobClass::source_open, State::off_network, true, true},
        {"an on-demand list", JobClass::on_demand, State::downloading, false, false},
        {"an on-demand list let go", JobClass::on_demand, State::downloading, true, false},
        {"an on-demand save let go", JobClass::on_demand, State::saving, true, false},
        {"a search's list let go", JobClass::search, State::downloading, true, false},
        {"a saved on-demand list let go", JobClass::list_read, State::off_network, true, false},
        {"a guide let go", JobClass::guide, State::downloading, true, false},
        {"a search of the other sources", JobClass::discovery, State::off_network, false, false},
    };
    for (const auto &row : cases)
    {
        SCOPED_TRACE(row.name);
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        model.use_saved_source(kA); // whatever the last round chose
        ASSERT_TRUE(list_shown(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto other = std::make_shared<Stubborn>(
            row.job_class, row.state != State::downloading, row.state == State::saving);
        model.jobs().run_now(other);
        ASSERT_TRUE(poll_until(model, [&] { return other->there.load(); }));
        if (row.let_go)
            model.jobs().cancel(other);
        model.use_saved_source(kB);
        if (row.waits)
        {
            polls(model);
            EXPECT_EQ(model.jobs().view().queued(JobClass::source_open), 1u);
            EXPECT_EQ(model.selected_source_id(), kA);
            EXPECT_EQ(first_name(model), "A one");
        }
        else
        {
            EXPECT_TRUE(list_shown(model));
            EXPECT_FALSE(other->ended());
        }
        other->done.store(true);
        EXPECT_TRUE(list_shown(model));
        EXPECT_EQ(model.selected_source_id(), kB);
        model.close();
        EXPECT_TRUE(settled(model));
    }
}

TEST_F(SourceOpen, AnOpenWaitsForBigMemoryBeingFreed)
{
    for (const bool small : {false, true})
    {
        SCOPED_TRACE(small);
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        model.use_saved_source(kA);
        ASSERT_TRUE(list_shown(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.jobs().freeing(); }));
        std::atomic<bool> freed{false};
        static int something = 0;
        model.jobs().dispose(std::shared_ptr<const void>(&something,
                                                         [&](const void *)
                                                         {
                                                             while (!freed.load())
                                                                 std::this_thread::yield();
                                                         }),
                             small);
        model.use_saved_source(kB);
        polls(model);
        EXPECT_EQ(model.jobs().view().queued(JobClass::source_open), small ? 0u : 1u);
        freed.store(true);
        EXPECT_TRUE(list_shown(model));
        model.close();
        EXPECT_TRUE(settled(model));
    }
}

TEST_F(SourceOpen, AnOpenWaitsForTheRemovalOfItsOwnFilesAlone)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto removal = [&](std::int64_t row)
    {
        auto job = std::make_shared<Stubborn>(JobClass::remove_files, false, false);
        model.jobs().run_now(job, {list_file(row)});
        return job;
    };
    const auto of_c = removal(kC);
    model.use_saved_source(kB);
    EXPECT_TRUE(list_shown(model));
    model.use_saved_source(kC);
    polls(model);
    EXPECT_EQ(model.jobs().view().queued(JobClass::source_open), 1u);
    EXPECT_EQ(model.selected_source_id(), kB);
    of_c->done.store(true);
    EXPECT_TRUE(list_shown(model));
    EXPECT_EQ(model.selected_source_id(), kC);
    model.close();
}

TEST_F(SourceOpen, ARefreshWaitsForAnOpen)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto other = std::make_shared<Stubborn>(JobClass::source_open, false, false);
    model.jobs().run_now(other);
    model.refresh();
    polls(model);
    EXPECT_TRUE(model.refreshing()); // queued
    EXPECT_FALSE(model.refresh_running());
    other->done.store(true);
    EXPECT_TRUE(poll_until(model, [&] { return model.refresh_running() || !model.refreshing(); }));
    model.close();
}

TEST_F(SourceOpen, GuideMatchAndChannelOrderMeanwhileAreTheShownSources)
{
    std::string id;
    {
        ptv::Model model(dir);
        const auto held = choose_b(model);
        id = model.channel(model.visible(0)).id;
        ASSERT_TRUE(model.set_guide_mapping(id, "guide.id"));
        ASSERT_TRUE(model.move_channel(id, 1));
        EXPECT_EQ(model.position_of(id), 1);
        host::release(held);
        ASSERT_TRUE(list_shown(model));
        EXPECT_EQ(first_name(model), "B one");
        EXPECT_EQ(model.channel(model.visible(0)).name, "B one"); // in its own order
        EXPECT_FALSE(model.move_channel(id, -1));
        EXPECT_FALSE(model.set_guide_mapping(id, "other.id"));
        model.close();
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.guide_mapping(kA), (std::map<std::string, std::string>{{id, "guide.id"}}));
    EXPECT_TRUE(library.guide_mapping(kB).empty());
    const auto order = library.channel_order(fingerprint(kA), false);
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[1], id);
    EXPECT_TRUE(library.channel_order(fingerprint(kB), false).empty());
}

TEST_F(SourceOpen, HomeRowsAreTheShownSources)
{
    {
        const ptv::jobs::AllowBlocking test("test"); // written here on purpose
        ptv::Library library;
        ASSERT_TRUE(library.open(file()));
        for (const auto row : {kA, kB})
        {
            iptv::Catalog list;
            ASSERT_EQ(iptv::LoadCatalog(list_file(row), &list), iptv::StoreStatus::ok);
            ASSERT_TRUE(library.observe_channels(row, list, now));
            ASSERT_TRUE(library.record_watch(row, list[0].id));
        }
    }
    ptv::Model model(dir);
    const auto held = choose_b(model);
    auto rows = model.home_items();
    ASSERT_EQ(rows[2].size(), 1u);
    EXPECT_EQ(rows[2][0].title, "A one");
    const auto id = rows[2][0].id;
    ASSERT_TRUE(model.play_home(id, false));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.library_source, kA);
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    rows = model.home_items();
    EXPECT_TRUE(rows[0].empty()); // the last channel is A's
    ASSERT_EQ(rows[2].size(), 1u);
    EXPECT_EQ(rows[2][0].title, "B one");
    EXPECT_FALSE(model.play_home(id, false)); // a row drawn before the swap
    EXPECT_FALSE(model.take_play_request(&request));
    model.close();
}

// ---- the keyboard open as the source changes ----

class SourceOpenKeyboard : public SourceOpen
{
  protected:
    static void press(ptv::LibrarySheet &sheet, hui::Action action)
    {
        hui::InputFrame input;
        input.connected = true;
        input.pressed = hui::action_bit(action);
        hui::ui::Feedback feedback;
        sheet.handle(input, feedback);
        sheet.update(0.016f);
    }
    // The channel's options, then its first row.
    static void ask_name(ptv::LibrarySheet &sheet, const std::string &id)
    {
        hui::ui::Feedback feedback;
        sheet.open(false, id, feedback);
        press(sheet, hui::Action::page_prev);
        press(sheet, hui::Action::confirm);
        ASSERT_EQ(host::keyboard_requests(), 1);
        ASSERT_EQ(host::keyboard_title(), "Rename channel");
    }
    static bool keyboard_open()
    {
        host::KeyboardPrompt prompt;
        return host::keyboard_prompt(&prompt);
    }
    void type(ptv::Model &model, const std::string &text)
    {
        ASSERT_TRUE(keyboard_open());
        host::set_keyboard_text(text);
        model.poll();
        EXPECT_FALSE(keyboard_open());
    }
};

TEST_F(SourceOpenKeyboard, ANameTypedIsSavedForTheChannelItWasAskedOn)
{
    std::string id;
    {
        ptv::Model model(dir);
        const auto held = choose_b(model);
        const hui::ui::Fonts fonts{};
        ptv::Shared shared(model, fonts, {});
        ptv::LibrarySheet sheet(shared);
        id = model.channel(0).id;
        ASSERT_NO_FATAL_FAILURE(ask_name(sheet, id));
        host::release(held);
        ASSERT_TRUE(list_shown(model));
        sheet.update(0.016f);
        EXPECT_FALSE(sheet.is_open());
        (void)model.take_notices();
        type(model, "Typed name");
        EXPECT_TRUE(model.take_notices().empty());
        EXPECT_EQ(first_name(model), "B one");
        model.use_saved_source(kA);
        ASSERT_TRUE(list_shown(model));
        ASSERT_TRUE(model.find(id).has_value());
        EXPECT_EQ(model.find(id)->name, "Typed name");
        model.close();
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.channel_names(fingerprint(kA)).at(id), "Typed name");
    EXPECT_TRUE(library.channel_names(fingerprint(kB)).empty());
}

// The way it happens: the phone chooses another source while the TV's keyboard is open.
TEST_F(SourceOpenKeyboard, APhoneSwitchLeavesTheKeyboardOpen)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::LibrarySheet sheet(shared);
    const std::string id(model.channel(0).id);
    ASSERT_NO_FATAL_FAILURE(ask_name(sheet, id));
    std::string output;
    ASSERT_EQ(model.remote_sources(R"({"operation":"select","id":6})", output), 200) << output;
    ASSERT_TRUE(list_shown(model));
    sheet.update(0.016f);
    ASSERT_EQ(model.selected_source_id(), kB);
    type(model, "Typed name");
    model.close();
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.channel_names(fingerprint(kA)).size(), 1u);
    EXPECT_TRUE(library.channel_names(fingerprint(kB)).empty());
}

TEST_F(SourceOpenKeyboard, AFolderNameTypedIsKept)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::LibrarySheet sheet(shared);
    hui::ui::Feedback feedback;
    sheet.open(true, std::string(model.channel(0).id), feedback);
    press(sheet, hui::Action::north);
    ASSERT_EQ(host::keyboard_title(), "New favorite folder");
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    sheet.update(0.016f);
    EXPECT_FALSE(sheet.is_open());
    type(model, "Evenings");
    EXPECT_EQ(model.folders(), std::vector<std::string>{"Evenings"});
    model.close();
}

TEST_F(SourceOpenKeyboard, AGuideMatchTypedIsSavedForItsChannel)
{
    std::string id;
    {
        ptv::Model model(dir);
        const auto held = choose_b(model);
        id = model.channel(0).id;
        model.edit_guide_mapping(0);
        ASSERT_TRUE(keyboard_open());
        host::release(held);
        ASSERT_TRUE(list_shown(model));
        (void)model.take_notices();
        type(model, "typed.id");
        EXPECT_TRUE(model.take_notices().empty());
        model.close();
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.guide_mapping(kA), (std::map<std::string, std::string>{{id, "typed.id"}}));
    EXPECT_TRUE(library.guide_mapping(kB).empty());
}

// Its source's list came back without the channel: the name waits for it.
TEST_F(SourceOpenKeyboard, TextForAChannelTheListNoLongerHasIsKept)
{
    std::string id;
    {
        ptv::Model model(dir);
        const auto held = choose_b(model);
        const hui::ui::Fonts fonts{};
        ptv::Shared shared(model, fonts, {});
        ptv::LibrarySheet sheet(shared);
        id = model.channel(0).id;
        ASSERT_NO_FATAL_FAILURE(ask_name(sheet, id));
        host::release(held);
        ASSERT_TRUE(list_shown(model));
        ASSERT_EQ(iptv::SaveCatalog(list_file(kA),
                                    iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,A three\n"
                                                           "https://server-3.invalid/three.ts\n",
                                                           fingerprint(kA))),
                  iptv::StoreStatus::ok);
        model.use_saved_source(kA);
        ASSERT_TRUE(list_shown(model));
        ASSERT_EQ(first_name(model), "A three");
        sheet.update(0.016f);
        type(model, "Typed name");
        model.close();
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_EQ(library.channel_names(fingerprint(kA)).at(id), "Typed name");
}

TEST_F(SourceOpenKeyboard, AGuideMatchTypedDuringAnUpdateIsSaved)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const std::string id(model.channel(0).id);
    model.edit_guide_mapping(0);
    ASSERT_TRUE(keyboard_open());
    const auto other = std::make_shared<Stubborn>(JobClass::source_open, false, false);
    model.jobs().run_now(other); // keeps the update waiting
    model.refresh();
    ASSERT_TRUE(model.refreshing());
    type(model, "typed.id");
    EXPECT_EQ(model.guide_match(id), "typed.id");
    other->done.store(true);
    EXPECT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.close();
}

// Its source is gone: nothing left to save it for, and that is said.
TEST_F(SourceOpenKeyboard, TextForARemovedSourceIsRefused)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::LibrarySheet sheet(shared);
    ASSERT_NO_FATAL_FAILURE(ask_name(sheet, std::string(model.channel(0).id)));
    ASSERT_TRUE(model.remove_source(kA));
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    (void)model.take_notices();
    type(model, "Typed name");
    EXPECT_FALSE(model.take_notices().empty());
    model.close();
    ptv::Library library;
    ASSERT_TRUE(library.open(file()));
    EXPECT_TRUE(library.channel_names(fingerprint(kA)).empty());
    EXPECT_TRUE(library.channel_names(fingerprint(kB)).empty());
}

// The same account at another address: its saved list stays on screen, as its identity does.
TEST_F(SourceOpen, AnAccountsNewAddressKeepsItsList)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto held = host::hold({"ptv-open", "read.open"});
    std::string output;
    ASSERT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":3,"kind":2,"name":"Source A","url":"https://moved.invalid","username":"user","schedule":2})",
            output),
        200)
        << output;
    ASSERT_EQ(model.saved_source(kA)->fingerprint, fingerprint(kA));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    EXPECT_EQ(first_name(model), "A one");
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(first_name(model), "A one");
    model.close();
}

// ---- an open that does not get to its end ----

TEST_F(SourceOpen, AnOpenCutShortEveryTimeEnds)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    for (int i = 0; i < 4; ++i) // the first and three more
    {
        const auto held = host::hold({"ptv-open", "read.open"});
        if (i == 0)
            model.use_saved_source(kB);
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << i;
        EXPECT_EQ(model.selected_source_id(), kA);
        model.jobs().interrupt();
        host::release(held);
    }
    ASSERT_TRUE(list_shown(model));
    // As a source without a saved list: nothing of A stays, and it is downloaded.
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_EQ(model.channel_count(), 0u);
    EXPECT_TRUE(model.refreshing());
    model.close();
}

// Its saved list is still good: choosing it again reads that, network or not.
TEST_F(SourceOpen, ChoosingASourceGivenUpOnReadsItsListAgain)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::set_network(false, "");
    ASSERT_NO_FATAL_FAILURE(give_up(model, [&] { model.use_saved_source(kB); }));
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_FALSE(model.has_catalog());
    model.use_saved_source(kB);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(first_name(model), "B one");
    model.close();
}

// Its thread does not start: asked three times more, a second, two and four later.
TEST_F(SourceOpen, AnOpenThatCannotStartIsAskedThreeTimes)
{
    for (const bool starts : {true, false})
    {
        SCOPED_TRACE(starts);
        std::uint64_t clock = 1000000;
        host::set_monotonic_us(clock);
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        model.use_saved_source(kA);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        // Asked, and refused by the console.
        const auto asked = [&]
        {
            polls(model);
            const auto view = model.jobs().view();
            EXPECT_TRUE(poll_until(model, [&] { return view.queued(JobClass::source_open) == 0; }));
            polls(model);
        };
        host::fail_next_thread_start("ptv-open");
        model.use_saved_source(kB);
        asked();
        for (const std::uint64_t wait : {1000000u, 2000000u, 4000000u})
        {
            EXPECT_TRUE(model.opening());
            EXPECT_EQ(first_name(model), "A one");
            if (wait == 4000000u && starts)
                host::fail_next_thread_start({});
            else
                host::fail_next_thread_start("ptv-open");
            host::set_monotonic_us(clock += wait - 100000);
            polls(model);
            EXPECT_TRUE(model.opening());
            host::set_monotonic_us(clock += 200000);
            asked();
        }
        host::fail_next_thread_start({});
        ASSERT_TRUE(list_shown(model));
        EXPECT_EQ(model.selected_source_id(), kB);
        EXPECT_EQ(first_name(model), starts ? "B one" : "");
        model.close();
        ASSERT_TRUE(settled(model));
        host::set_monotonic_us(0);
    }
}

// The results' read ends too, and the menu goes on without them.
TEST_F(SourceOpen, ResultsCutShortEveryTimeEnd)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.close();
    const auto before = threads("ptv-results");
    for (int i = 0; i < 4; ++i)
    {
        const auto held = host::hold({"ptv-results", "read.open"});
        if (i == 0)
        {
            ASSERT_TRUE(model.open());
        }
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << i;
        model.jobs().interrupt();
        host::release(held);
    }
    EXPECT_TRUE(poll_until(model, [&] { return idle(model); }));
    polls(model);
    EXPECT_EQ(threads("ptv-results"), before + 4);
    EXPECT_EQ(first_name(model), "A one");
    model.close();
}

// Memory or the drive fails the read of the list on screen again: it stays, and nothing is
// downloaded. A file that is gone does empty it.
TEST_F(SourceOpen, ARereadThatFailsKeepsTheListOnScreen)
{
    for (const int error : {SQLITE_NOMEM, SQLITE_IOERR})
        for (const bool recovers : {true, false})
        {
            SCOPED_TRACE(testing::Message() << "error " << error << (recovers ? ", twice" : ""));
            std::uint64_t clock = 1000000;
            host::set_monotonic_us(clock);
            io_vfs::Refusing refusing;
            ptv::Model model(dir);
            ASSERT_TRUE(opened(model));
            ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
            const auto downloads = threads("iptv-catalog");
            std::atomic<unsigned> asked{0};
            io_vfs::Refusing::on_open = [&, file = list_file(kA)](const std::string &name)
            { return name == file && (++asked <= 2 || !recovers) ? error : SQLITE_OK; };
            ASSERT_NO_FATAL_FAILURE(rename_a(model));
            const auto read = [&](unsigned times)
            {
                EXPECT_TRUE(poll_until(model,
                                       [&] {
                                           return asked.load() == times &&
                                                  model.jobs().view().running(
                                                      JobClass::source_open) == 0;
                                       }))
                    << times;
                polls(model);
                EXPECT_EQ(first_name(model), "A one");
                EXPECT_FALSE(model.list_coming());
                EXPECT_FALSE(model.refreshing());
            };
            read(1);
            EXPECT_TRUE(model.opening());
            host::set_monotonic_us(clock += 1100000);
            read(2);
            EXPECT_TRUE(model.opening());
            host::set_monotonic_us(clock += 2100000);
            read(3);
            if (!recovers)
            {
                EXPECT_TRUE(model.opening());
                host::set_monotonic_us(clock += 4100000);
                read(4);
            }
            EXPECT_FALSE(model.opening());
            EXPECT_EQ(model.channel_count(), 2u);
            EXPECT_EQ(threads("iptv-catalog"), downloads);
            model.close();
            ASSERT_TRUE(settled(model));
            host::set_monotonic_us(0);
        }
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    std::filesystem::remove(list_file(kA));
    ASSERT_NO_FATAL_FAILURE(rename_a(model));
    ASSERT_TRUE(list_shown(model));
    EXPECT_FALSE(model.has_catalog());
    EXPECT_TRUE(model.refreshing());
    model.close();
}

// Memory or the drive fails the read of a list that is not on screen, on a switch or at the start:
// it is asked for again, and never downloaded unasked.
TEST_F(SourceOpen, AListThatCannotBeReadIsNotDownloaded)
{
    struct Case
    {
        bool start;
        int error;
        unsigned failures, reads;
    };
    // Four reads; with A's list gone from memory, four more.
    for (const auto &[start, error, failures, reads] :
         {Case{false, SQLITE_NOMEM, 2, 3}, Case{false, SQLITE_NOMEM, 4, 5},
          Case{false, SQLITE_NOMEM, 99, 8}, Case{false, SQLITE_IOERR, 2, 3},
          Case{false, SQLITE_IOERR, 99, 4}, Case{true, SQLITE_IOERR, 2, 3},
          Case{true, SQLITE_IOERR, 99, 4}, Case{true, SQLITE_NOMEM, 2, 3},
          Case{true, SQLITE_NOMEM, 99, 4}, Case{true, SQLITE_FULL, 2, 3}})
    {
        SCOPED_TRACE(testing::Message() << (start ? "start" : "switch") << ", error " << error
                                        << ", " << failures << " times");
        std::filesystem::remove_all(dir); // the case before chose another source
        SetUp();
        ASSERT_FALSE(HasFatalFailure());
        std::uint64_t clock = 1000000;
        host::set_monotonic_us(clock);
        io_vfs::Refusing refusing;
        ptv::Model model(dir);
        std::atomic<unsigned> asked{0};
        const auto fail = [&, most = failures, code = error](std::int64_t row)
        {
            io_vfs::Refusing::on_open =
                [&asked, most, code, file = list_file(row)](const std::string &name)
            { return name == file && ++asked <= most ? code : SQLITE_OK; };
        };
        const auto source = start ? kA : kB;
        const auto downloads = threads("iptv-catalog");
        if (start)
        {
            fail(kA);
            ASSERT_TRUE(model.open());
        }
        else
        {
            ASSERT_TRUE(opened(model));
            ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
            fail(kB);
            model.use_saved_source(kB);
        }
        ASSERT_TRUE(poll_until(model,
                               [&]
                               {
                                   if (!start && asked.load() < 4 && model.opening())
                                   {
                                       EXPECT_EQ(first_name(model), "A one");
                                   }
                                   if (asked.load() > 4 && model.opening())
                                   {
                                       EXPECT_FALSE(model.has_catalog()); // A's has gone
                                   }
                                   host::set_monotonic_us(clock += 50000);
                                   return !model.opening();
                               }));
        polls(model);
        EXPECT_EQ(asked.load(), reads);
        EXPECT_EQ(model.selected_source_id(), source);
        EXPECT_EQ(threads("iptv-catalog"), downloads);
        EXPECT_FALSE(model.refreshing());
        const bool read = failures < reads;
        EXPECT_EQ(model.has_catalog(), read);
        EXPECT_EQ(model.catalog_failed(), !read);
        if (read)
        {
            EXPECT_EQ(first_name(model), start ? "A one" : "B one");
        }
        else
        {
            EXPECT_EQ(model.source_title(), "The channel list could not be loaded");
            EXPECT_EQ(model.catalog_error(),
                      std::string(start ? "Source A" : "Source B") +
                          (error == SQLITE_NOMEM ? ": Not enough memory"
                                                 : ": The drive could not be read"));
            // Chosen again its file is read again, and an update asked for is made.
            io_vfs::Refusing::on_open = nullptr;
            model.use_saved_source(source);
            EXPECT_TRUE(model.opening());
            model.refresh();
            ASSERT_TRUE(poll_until(model,
                                   [&]
                                   {
                                       host::set_monotonic_us(clock += 50000);
                                       return idle(model);
                                   }));
            EXPECT_TRUE(model.has_catalog());
            EXPECT_FALSE(model.catalog_failed());
            EXPECT_EQ(threads("iptv-catalog"), downloads + 1);
        }
        model.close();
        ASSERT_TRUE(settled(model));
        host::set_monotonic_us(0);
    }
}

// What the user asks for is done: an update during the reads that fail, and one of a list that is
// too long, which is looked at once and never read.
TEST_F(SourceOpen, AnUpdateAskedForIsMadeWithoutAReadableList)
{
    for (const bool too_long : {false, true})
    {
        SCOPED_TRACE(too_long);
        std::filesystem::remove_all(dir);
        SetUp();
        ASSERT_FALSE(HasFatalFailure());
        std::uint64_t clock = 1000000;
        host::set_monotonic_us(clock);
        io_vfs::Refusing refusing;
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto reads = threads("ptv-open");
        const auto downloads = threads("iptv-catalog");
        if (too_long)
            std::filesystem::resize_file(list_file(kB), std::uintmax_t{3} << 30);
        else
            io_vfs::Refusing::on_open = [file = list_file(kB)](const std::string &name)
            { return name == file ? SQLITE_IOERR : SQLITE_OK; };
        model.use_saved_source(kB);
        if (!too_long)
            model.refresh();
        ASSERT_TRUE(poll_until(model,
                               [&]
                               {
                                   host::set_monotonic_us(clock += 50000);
                                   return !model.opening();
                               }));
        EXPECT_EQ(threads("ptv-open"), reads + (too_long ? 1 : 4));
        if (too_long)
        {
            polls(model);
            EXPECT_EQ(threads("iptv-catalog"), downloads);
            EXPECT_EQ(model.catalog_error(),
                      "Source B: The channel list is larger than this app can load.");
            model.retry_list();
            EXPECT_FALSE(model.opening());
        }
        EXPECT_TRUE(model.refreshing());
        ASSERT_TRUE(poll_until(model, [&] { return threads("iptv-catalog") == downloads + 1; }));
        model.close();
        ASSERT_TRUE(settled(model));
        host::set_monotonic_us(0);
    }
}

// Without memory for the channels the films go first, however the list is asked for again, and are
// back once the read has ended.
TEST_F(SourceOpen, TryingAgainForMemoryFreesTheOnDemandLists)
{
    ASSERT_NO_FATAL_FAILURE(save_films(30));
    std::uint64_t clock = 1000000;
    host::set_monotonic_us(clock);
    const auto downloads = threads("iptv-catalog");
    const auto fetches = host::fetch_count();
    io_vfs::Refusing refusing;
    for (const bool chosen : {false, true}) // Try again, or the source chosen again
    {
        io_vfs::Refusing::on_open = [file = list_file(kA)](const std::string &name)
        { return name == file ? SQLITE_NOMEM : SQLITE_OK; };
        ptv::Model model(dir);
        const auto ended = [&]
        {
            return poll_until(model,
                              [&]
                              {
                                  host::set_monotonic_us(clock += 50000);
                                  return !model.opening();
                              });
        };
        const auto films = [&]
        {
            return poll_until(model, [&] { return model.vod().loaded() && !model.vod().busy(); }) &&
                   model.vod().catalog().size() == 30u;
        };
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(ended());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(films());
        ASSERT_GT(model.long_lists(), 0u);
        for (const bool recovers : {false, true})
        {
            SCOPED_TRACE(testing::Message()
                         << (chosen ? "chosen" : "Try again") << (recovers ? ", recovers" : ""));
            if (recovers)
                io_vfs::Refusing::on_open = nullptr;
            if (chosen)
                model.use_saved_source(kA);
            else
                model.retry_list();
            ASSERT_TRUE(model.opening());
            EXPECT_EQ(model.long_lists(), 0u);
            model.use_saved_source(kA); // once more meanwhile
            ASSERT_TRUE(model.opening());
            EXPECT_EQ(model.long_lists(), 0u);
            EXPECT_TRUE(model.list_coming()); // the screen says "Loading"
            ASSERT_TRUE(ended());
            EXPECT_EQ(model.has_catalog(), recovers);
            EXPECT_TRUE(films());
        }
        model.close();
        ASSERT_TRUE(settled(model));
    }
    EXPECT_EQ(threads("iptv-catalog"), downloads);
    EXPECT_EQ(host::fetch_count(), fetches);
    host::set_monotonic_us(0);
}

// A read that fails anywhere in the file says so, and leaves the older backup where it is.
TEST_F(SourceOpen, AFailedReadIsNeverADamagedFile)
{
    const ptv::jobs::AllowBlocking test("test");
    const auto file = list_file(kA);
    std::filesystem::copy_file(list_file(kB), file + ".bak");
    unsigned failed = 0;
    for (const bool once : {false, true})
        for (std::uint64_t at = 1; at < 200; ++at)
        {
            io_vfs::Scope io;
            io_vfs::fail_read_from = at;
            io_vfs::fail_once = once;
            iptv::Catalog list;
            const auto loaded = iptv::LoadCatalog(file, &list);
            const bool reached = io_vfs::counts.reads >= at;
            if (loaded == iptv::StoreStatus::ok)
                EXPECT_EQ(list.source_id, fingerprint(kA)) << at;
            else
                EXPECT_EQ(loaded, iptv::StoreStatus::io_error) << at;
            ASSERT_TRUE(std::filesystem::exists(file + ".bak")) << at;
            failed += loaded != iptv::StoreStatus::ok;
            if (!reached)
                break;
        }
    EXPECT_GT(failed, 4u);
}

// What playback found out is asked for again when its file could not be read, a few times.
TEST_F(SourceOpen, PlaybackResultsThatCouldNotBeReadAreAskedAgain)
{
    {
        const ptv::jobs::AllowBlocking test("test");
        iptv::Catalog list;
        ASSERT_EQ(iptv::LoadCatalog(list_file(kA), &list), iptv::StoreStatus::ok);
        ASSERT_EQ(iptv::RecordPlaybackResult(history(), fingerprint(kA), std::string(list[0].id),
                                             false, -1),
                  iptv::StoreStatus::ok);
    }
    for (const bool recovers : {true, false})
    {
        SCOPED_TRACE(recovers);
        std::uint64_t clock = 1000000;
        host::set_monotonic_us(clock);
        io_vfs::Refusing refusing;
        std::atomic<unsigned> asked{0};
        io_vfs::Refusing::on_open = [&, file = history()](const std::string &name)
        { return name == file && (++asked <= 2 || !recovers) ? SQLITE_IOERR : SQLITE_OK; };
        const auto before = threads("ptv-results");
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        EXPECT_EQ(first_name(model), "A one");
        EXPECT_TRUE(poll_until(model,
                               [&]
                               {
                                   host::set_monotonic_us(clock += 100000);
                                   return idle(model);
                               }));
        EXPECT_EQ(model.channel(0).playback_status,
                  recovers ? iptv::PlaybackStatus::failed : iptv::PlaybackStatus::unknown);
        EXPECT_EQ(threads("ptv-results"), before + (recovers ? 2 : 4));
        model.close();
        ASSERT_TRUE(settled(model));
        host::set_monotonic_us(0);
    }
}

// A's form is finished while its list is downloaded, and the download cannot be saved: what was
// downloaded stays, and the update asked for meanwhile is still made.
TEST_F(SourceOpen, ADownloadedListIsNotReplacedByTheFileItCouldNotSave)
{
    for (const bool asked : {false, true})
    {
        SCOPED_TRACE(asked);
        io_vfs::Refusing refusing;
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto before = threads("iptv-catalog");
        reply(5);
        io_vfs::Refusing::on_open = [file = list_file(kA) + ".new"](const std::string &name)
        { return name == file ? SQLITE_IOERR : SQLITE_OK; };
        ASSERT_NO_FATAL_FAILURE(begin_edit(model));
        const auto ending = host::hold({"iptv-catalog", "end"});
        model.refresh();
        ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
        ASSERT_NO_FATAL_FAILURE(finish_edit(model));
        ASSERT_TRUE(model.opening());
        if (asked)
            model.refresh();
        host::release(ending);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        polls(model);
        EXPECT_EQ(model.channel_count(), 5u);
        EXPECT_FALSE(model.opening());
        EXPECT_EQ(threads("iptv-catalog"), before + (asked ? 2 : 1));
        model.use_saved_source(kA); // nothing is owed
        EXPECT_FALSE(model.opening());
        model.close();
        ASSERT_TRUE(settled(model));
    }
}

// ---- what else is said and done meanwhile ----

// Room for B's list: of A only the live one stays. Chosen again, A's films are read from the disk.
TEST_F(SourceOpen, TheOnDemandListsGoAsAnotherSourceIsChosenAndComeBack)
{
    ASSERT_NO_FATAL_FAILURE(save_films(30));
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::VodScreen screen(shared);
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    screen.enter();
    ASSERT_TRUE(poll_until(model, [&] { return model.vod().loaded() && !model.vod().busy(); }));
    ASSERT_EQ(model.vod().catalog().size(), 30u);
    const int fetches = host::fetch_count();
    // What the screen goes by to say "Loading" instead of "No matching titles".
    const auto called_empty = [&]
    {
        screen.update();
        return model.vod().catalog().empty() && !model.list_coming() && !model.vod().busy() &&
               !model.vod().requested();
    };
    for (const bool detour : {false, true})
    {
        SCOPED_TRACE(detour);
        const auto held = host::hold({"ptv-open", "read.open"});
        model.use_saved_source(kB);
        EXPECT_EQ(model.long_lists(), 0u);
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
        if (detour)
            model.use_saved_source(kC);
        screen.enter(); // the tab opened meanwhile reads nothing either
        for (int i = 0; i < 20; ++i)
        {
            model.poll();
            EXPECT_FALSE(called_empty());
        }
        EXPECT_EQ(model.long_lists(), 0u);
        EXPECT_EQ(first_name(model), "A one");
        model.use_saved_source(kA);
        EXPECT_FALSE(called_empty());
        host::release(held);
        ASSERT_TRUE(poll_until(model,
                               [&]
                               {
                                   EXPECT_FALSE(called_empty());
                                   return model.vod().loaded();
                               }));
        EXPECT_EQ(model.vod().catalog().size(), 30u);
        EXPECT_EQ(model.selected_source_id(), kA);
    }
    // The search's copies as well.
    const auto found = [&] { return model.search_results("Film").size(); };
    model.begin_search();
    ASSERT_TRUE(poll_until(model, [&] { return found() == 60; }));
    auto held = host::hold({"ptv-open", "read.open"});
    model.use_saved_source(kB);
    EXPECT_EQ(model.long_lists(), 0u);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    model.use_saved_source(kA); // ends the search: its sheet begins it again
    model.begin_search();
    EXPECT_TRUE(poll_until(model, [&] { return found() == 60; }));
    host::release(held);
    EXPECT_EQ(host::fetch_count(), fetches);
    // With A's own list still to be read again the search goes on.
    held = host::hold({"ptv-open", "read.open"});
    ASSERT_NO_FATAL_FAILURE(rename_a(model));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    model.begin_search();
    ASSERT_TRUE(poll_until(model, [&] { return found() == 60 && !model.vod().busy(); }));
    model.use_saved_source(kB);
    EXPECT_EQ(model.long_lists(), 0u);
    model.use_saved_source(kA);
    EXPECT_TRUE(poll_until(model, [&] { return found() == 60; }));
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    model.use_saved_source(kB);
    ASSERT_TRUE(list_shown(model));
    EXPECT_FALSE(model.vod().aside());
    EXPECT_EQ(model.vod().catalog().size(), 0u);
    model.close();
}

// The list on screen read again takes nothing away: a search without matches is still that.
TEST_F(SourceOpen, ARereadIsNotCalledLoading)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.set_query("nothing has this name");
    const auto held = host::hold({"ptv-open", "read.open"});
    ASSERT_NO_FATAL_FAILURE(rename_a(model));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    ASSERT_TRUE(model.opening());
    EXPECT_FALSE(model.list_coming());
    EXPECT_NE(model.search_empty(), ptv::ModelStatus::search_wait_channels);
    model.use_saved_source(kB);
    EXPECT_TRUE(model.list_coming());
    EXPECT_EQ(model.search_empty(), ptv::ModelStatus::search_wait_channels);
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    model.close();
}

// A's update waits its turn as A's form is finished, or as A is left for B and chosen again: it
// is still made.
TEST_F(SourceOpen, AnUpdateNotBegunIsNotForgotten)
{
    for (const bool left : {false, true})
    {
        SCOPED_TRACE(left);
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const unsigned wanted = left ? 6 : 5;
        reply(wanted);
        if (!left)
        {
            ASSERT_NO_FATAL_FAILURE(begin_edit(model));
        }
        const auto other = std::make_shared<Stubborn>(JobClass::source_open, false, false);
        model.jobs().run_now(other); // keeps the update waiting
        model.refresh();
        ASSERT_TRUE(model.refreshing());
        ASSERT_FALSE(model.refresh_running());
        if (left)
        {
            model.use_saved_source(kB);
            model.use_saved_source(kA);
        }
        else
        {
            ASSERT_NO_FATAL_FAILURE(finish_edit(model));
        }
        other->done.store(true);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        EXPECT_EQ(model.selected_source_id(), kA);
        EXPECT_EQ(model.channel_count(), wanted);
        model.close();
        ASSERT_TRUE(settled(model));
    }
}

// An address edit has its list read again; choosing another source and back does not drop that.
TEST_F(SourceOpen, ARereadAfterAnEditIsNotForgotten)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto held = host::hold({"ptv-open", "read.open"});
    std::string output;
    ASSERT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":3,"kind":2,"name":"Source A","url":"https://moved.invalid","username":"user","schedule":2})",
            output),
        200)
        << output;
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    model.use_saved_source(kB);
    EXPECT_EQ(model.chosen_source_id(), kB);
    model.use_saved_source(kA);
    EXPECT_EQ(model.chosen_source_id(), kA);
    EXPECT_TRUE(model.opening());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(first_name(model), "A one");
    model.use_saved_source(kA); // nothing is owed any more
    EXPECT_FALSE(model.opening());
    model.close();
}

TEST_F(SourceOpen, TheChosenSourceIsNotTurnedOffWhileItOpens)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    EXPECT_FALSE(model.set_source_enabled(kB, false));
    EXPECT_FALSE(model.set_source_enabled(kA, false)); // still on screen
    EXPECT_TRUE(model.set_source_enabled(kC, false));
    EXPECT_TRUE(model.source_prefs(kB).enabled);
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(first_name(model), "B one");
    model.close();
}

// A's daily update falls due meanwhile: B, updated by hand alone, is not downloaded for it.
TEST_F(SourceOpen, AScheduledUpdateWaitsForTheNewList)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_TRUE(model.set_schedule(kA, ptv::RefreshSchedule::daily));
    const auto held = choose_b(model);
    host::set_unix_time(now + 40ull * 86400);
    polls(model);
    EXPECT_FALSE(model.refreshing());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    EXPECT_EQ(model.selected_source_id(), kB);
    EXPECT_FALSE(model.refreshing());
    model.close();
}

// A check's results are being written as B opens: B shows without them, then with them.
TEST_F(SourceOpen, CheckResultsBeingWrittenAreReadOnceTheyAre)
{
    const auto checks = ptv::SourcePaths::of(dir, kB, iptv::SourceKind::Xtream).checks;
    {
        const ptv::jobs::AllowBlocking test("test");
        iptv::Catalog list;
        ASSERT_EQ(iptv::LoadCatalog(list_file(kB), &list), iptv::StoreStatus::ok);
        auto identity = fingerprint(kB);
        for (int i = 0; i < 3; ++i) // no request headers: three empty texts
            identity = (identity ^ 255) * 1099511628211ull;
        ptv::CheckStore store;
        ASSERT_TRUE(store.open(checks, identity));
        ASSERT_TRUE(store.save(list[0].id, ptv::check_fingerprint(list[0]),
                               {ptv::ProbeOutcome::missing, 404}, now));
        ASSERT_TRUE(store.flush());
    }
    ptv::Model model(dir);
    const auto held = choose_b(model);
    ASSERT_TRUE(model.cache_gate().try_acquire(checks));
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    ASSERT_EQ(first_name(model), "B one");
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::unknown);
    model.cache_gate().release(checks);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::failed);
    model.close();
}

TEST_F(SourceOpen, TheFilterPanelClosesWithItsSource)
{
    ptv::Model model(dir);
    const auto held = choose_b(model);
    const hui::ui::Fonts fonts{};
    ptv::Shared shared(model, fonts, {});
    ptv::VodScreen screen(shared);
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    screen.enter();
    hui::InputFrame input;
    input.pressed = hui::action_bit(hui::Action::r3);
    hui::ui::Feedback feedback;
    screen.handle(input, feedback);
    polls(model);
    screen.update();
    ASSERT_TRUE(screen.filters_open());
    host::release(held);
    ASSERT_TRUE(list_shown(model));
    screen.update();
    EXPECT_FALSE(screen.filters_open());
    model.close();
}

// Another account typed while the old one's list is downloaded: that list is not shown as its own.
TEST_F(SourceOpenKeyboard, AnUpdateOfTheAccountBeforeAnEditIsNotShown)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    reply(1);
    model.edit_saved_source(kA);
    model.poll();
    ASSERT_TRUE(keyboard_open());
    const auto ending = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    for (const char *text : {"https://another.invalid", "other", "secret"})
    {
        ASSERT_TRUE(poll_until(model, [&] { return keyboard_open(); }));
        host::set_keyboard_text(text);
        model.poll();
    }
    ASSERT_NE(model.saved_source(kA)->fingerprint, fingerprint(kA));
    EXPECT_EQ(model.channel_count(), 0u);
    host::release(ending);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               EXPECT_EQ(model.channel_count(), 0u);
                               return idle(model);
                           }));
    model.close();
}

// ---- how long it takes ----

std::uint64_t cpu_us()
{
    timespec time{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
    return static_cast<std::uint64_t>(time.tv_sec) * 1000000u +
           static_cast<std::uint64_t>(time.tv_nsec) / 1000u;
}

// The index comes sorted by the names given: the interface thread does not build it again.
// It would at every switch: the best of three, so a busy machine passes.
TEST_F(SourceOpen, ALongRenamedListIsNotSortedOnTheInterfaceThread)
{
    ASSERT_EQ(iptv::SaveCatalog(list_file(kB), iptv::ParseExtendedM3u(large_list::playlist(60000),
                                                                      fingerprint(kB))),
              iptv::StoreStatus::ok);
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    model.use_saved_source(kB);
    ASSERT_TRUE(list_shown(model, std::chrono::seconds(20)));
    ASSERT_TRUE(model.rename_channel(model.channel(0).id, "Renamed"));
    auto building = std::numeric_limits<std::uint64_t>::max(), swap = building;
    iptv::Catalog list;
    {
        const ptv::jobs::AllowBlocking test("test");
        ASSERT_EQ(iptv::LoadCatalog(list_file(kB), &list), iptv::StoreStatus::ok);
    }
    for (int i = 0; i < 3; ++i)
    {
        ptv::CatalogIndex index;
        const auto begun = cpu_us();
        index.build(list, {{std::string(list[0].id), "Renamed"}});
        building = std::min(building, cpu_us() - begun);
        model.use_saved_source(kA);
        ASSERT_TRUE(list_shown(model));
        const auto held = host::hold({"ptv-open", "read.open"});
        model.use_saved_source(kB);
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
        host::release(held);
        std::uint64_t longest = 0;
        ASSERT_TRUE(poll_until(model,
                               [&, from = cpu_us()]() mutable
                               {
                                   longest = std::max(longest, cpu_us() - from);
                                   from = cpu_us();
                                   return !model.opening();
                               }));
        EXPECT_EQ(first_name(model), "Renamed");
        swap = std::min(swap, longest);
    }
    std::printf("swap frame %llu us, index %llu us\n", static_cast<unsigned long long>(swap),
                static_cast<unsigned long long>(building));
    EXPECT_LT(swap, building * 3 / 4);
    model.close();
}

// Nothing is waited for when nothing else runs: read from the choice on, shown in the next frame.
TEST_F(SourceOpen, AShortListIsShownAtOnce)
{
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto held = host::hold({"ptv-open", "read.open"});
    model.use_saved_source(kB);
    const auto view = model.jobs().view();
    EXPECT_EQ(view.queued(JobClass::source_open), 0u);
    EXPECT_EQ(view.running(JobClass::source_open), 1u);
    host::release(held);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (view.running(JobClass::source_open) != 0 && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    model.poll();
    EXPECT_FALSE(model.opening());
    EXPECT_EQ(first_name(model), "B one");
    model.close();
}

// The job's 512 KiB stack holds for the longest lists, index included.
TEST_F(SourceOpen, ALongListOpensOnTheJobsStack)
{
    ASSERT_EQ(iptv::SaveCatalog(list_file(kA), iptv::ParseExtendedM3u(large_list::playlist(200000),
                                                                      fingerprint(kA))),
              iptv::StoreStatus::ok);
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model, std::chrono::seconds(60)));
    EXPECT_EQ(model.channel_count(), 200000u);
    model.close();
}
} // namespace
