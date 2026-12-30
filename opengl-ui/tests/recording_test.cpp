// ProsperoTV - Real file writes, durable schedules and cancellation regressions.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/recording.hpp"
#include "tv/model.hpp"
#include "tv/status_text.hpp"
#include "host_platform.hpp"
#include "iptv_store.h"
#include "iptv_xtream.h"
#include "list_shown.hpp"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <atomic>
#include <chrono>
#include <csignal>
#include <sys/resource.h>
#include <cstdlib>
namespace
{
namespace fs = std::filesystem;
class RecordingTest : public ::testing::Test
{
  protected:
    std::string dir;
    void SetUp() override
    {
        host::reset();
        char name[] = "/tmp/prosperotv-record-XXXXXX";
        dir = mkdtemp(name);
        host::set_unix_time(1000);
        fs::create_directory(dir + "/usb0");
        std::ofstream(dir + "/stream.ts") << std::string(188 * 4000, 'G');
        host::set_network(true, dir + "/stream.ts");
    }
    void TearDown() override
    {
        host::reset();
        fs::remove_all(dir);
    }
    static void wait(ptv::Recorder &r)
    {
        for (unsigned i = 0; i < 600 && !r.done(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ASSERT_TRUE(r.done());
        r.finish();
    }
};
TEST_F(RecordingTest, WritesBytesAndFinalizesOnlyAfterSuccessfulFlush)
{
    ptv::Recorder recorder;
    ptv::RecordingInput input;
    input.url = "https://test.invalid/live.ts";
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 1));
    wait(recorder);
    ASSERT_TRUE(recorder.succeeded()) << recorder.result();
    EXPECT_EQ(recorder.bytes(), 188u * 4000u);
    EXPECT_EQ(fs::file_size(recorder.result()), recorder.bytes());
    EXPECT_FALSE(fs::exists(recorder.result() + ".partial"));
    // The same identity must not replace an earlier recording.
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 1));
    wait(recorder);
    EXPECT_FALSE(recorder.succeeded());
    EXPECT_EQ(fs::file_size(dir + "/usb0/ProsperoTV-1000-1.ts"), 188u * 4000u);
}
TEST_F(RecordingTest, CancelAndUnplugDoNotClaimSuccess)
{
    host::set_network(true, dir + "/stream.ts", 200);
    ptv::Recorder recorder;
    ptv::RecordingInput input;
    input.url = "https://test.invalid/live.ts";
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 2));
    recorder.cancel();
    wait(recorder);
    EXPECT_FALSE(recorder.succeeded());
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 3));
    for (unsigned i = 0; i < 100 && !fs::exists(dir + "/usb0/ProsperoTV-1000-3.ts.partial"); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    fs::rename(dir + "/usb0", dir + "/removed");
    wait(recorder);
    EXPECT_FALSE(recorder.succeeded());
    EXPECT_NE(recorder.result().find("disconnected"), std::string::npos);
}
TEST_F(RecordingTest, CancelDoesNotWait)
{
    ptv::Recorder recorder;
    ptv::RecordingInput input;
    input.url = "https://test.invalid/live.ts";
    const auto held = host::hold({"iptv-record", "start"});
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 5));
    for (unsigned i = 0; i < 600 && !host::held(held); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ASSERT_TRUE(host::held(held));
    std::atomic<bool> returned{false};
    std::thread watchdog(
        [&]
        {
            for (unsigned i = 0; i < 200 && !returned.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            host::release(held); // a cancel that waits is let go, so the test fails, not hangs
        });
    recorder.cancel();
    EXPECT_TRUE(host::held(held)); // returned with the job still held
    returned.store(true);
    watchdog.join();
    EXPECT_TRUE(recorder.active());
    wait(recorder);
    EXPECT_FALSE(recorder.active());
    EXPECT_FALSE(recorder.succeeded());
    EXPECT_FALSE(fs::exists(dir + "/usb0/ProsperoTV-1000-5.ts"));
}
TEST_F(RecordingTest, FileWriteFailureKeepsPartialAndReportsFailure)
{
    struct rlimit previous
    {
    };
    ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &previous), 0);
    struct rlimit limit = previous;
    limit.rlim_cur = 1024;
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &limit), 0);
    ptv::Recorder recorder;
    ptv::RecordingInput input;
    input.url = "https://test.invalid/live.ts";
    const bool started = recorder.start(input, dir + "/usb0", 1100, 1000, 4);
    if (started)
        wait(recorder);
    EXPECT_EQ(setrlimit(RLIMIT_FSIZE, &previous), 0);
    std::signal(SIGXFSZ, handler);
    ASSERT_TRUE(started);
    EXPECT_FALSE(recorder.succeeded());
    EXPECT_TRUE(fs::exists(dir + "/usb0/ProsperoTV-1000-4.ts.partial"));
}
TEST_F(RecordingTest, PersistsSchedulesRejectsConflictsAndMarksInterruptedJobs)
{
    const auto database = dir + "/jobs.sqlite3";
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(database));
        ptv::ProgrammeJob first;
        first.source = 1;
        first.channel = "a";
        first.title = "Programme";
        first.start = 1100;
        first.end = 1200;
        first.recording = true;
        first.drive = dir + "/usb0";
        ASSERT_TRUE(jobs.save(first));
        auto overlap = first;
        overlap.start = 1150;
        overlap.end = 1300;
        EXPECT_FALSE(jobs.save(overlap));
        auto reminder = first;
        reminder.recording = false;
        ASSERT_TRUE(jobs.save(reminder));
        ASSERT_TRUE(jobs.finish(first.id, 1, "Recording"));
    }
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(database));
    const auto rows = jobs.list();
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].state, 3);
    EXPECT_EQ(rows[1].state, 0);
    ASSERT_TRUE(jobs.remove(rows[0].id));
    EXPECT_EQ(jobs.list().size(), 1u);
}
// A read that another connection holds up is not kept: the next one finds the schedule.
TEST_F(RecordingTest, ABusyReadDoesNotHideTheSchedule)
{
    const auto database = dir + "/jobs.sqlite3";
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(database));
        ptv::ProgrammeJob job;
        job.source = 1;
        job.channel = "a";
        job.title = "Programme";
        job.start = 1100;
        job.end = 1200;
        ASSERT_TRUE(jobs.save(job));
    }
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(database));
    sqlite3 *other = nullptr;
    ASSERT_EQ(sqlite3_open_v2(database.c_str(), &other, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(other, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_TRUE(jobs.list().empty()); // BUSY
    ASSERT_EQ(sqlite3_exec(other, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(other);
    EXPECT_EQ(jobs.list().size(), 1u);
}
TEST_F(RecordingTest, ReminderFiresOnceAfterReopeningProfile)
{
    std::ofstream(dir + "/list.m3u")
        << "#EXTM3U\n#EXTINF:-1,Channel\nhttps://test.invalid/live.ts\n";
    host::set_network(true, dir + "/list.m3u");
    host::add_playlist_source(dir);
    {
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        for (unsigned i = 0; i < 400 && model.refreshing(); ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        model.poll();
        ASSERT_EQ(model.channel_count(), 1u);
        ASSERT_TRUE(model.schedule_programme(0, {1050, 1100, "Next show", {}, {}}, false));
        model.close();
    }
    host::set_unix_time(1050);
    ptv::Model reopened(dir);
    ASSERT_TRUE(opened(reopened));
    reopened.poll_programme_jobs();
    EXPECT_EQ(reopened.programme_notice(), "Programme starting: Next show");
    const auto jobs = reopened.programme_jobs();
    ASSERT_EQ(jobs.size(), 1u);
    EXPECT_EQ(jobs[0].state, 2);
    (void)reopened.take_notices();
    host::set_unix_time(1051);
    reopened.poll_programme_jobs();
    EXPECT_TRUE(reopened.take_notices().empty());
    reopened.close();
}
TEST_F(RecordingTest, LockedProfileDoesNotShowOrRunSavedProgrammeJobs)
{
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 1;
        job.channel = "protected";
        job.title = "Private title";
        job.start = 1000;
        job.end = 1100;
        ASSERT_TRUE(jobs.save(job));
        ptv::Parental parental;
        ASSERT_TRUE(parental.load(dir + "/prosperotv-parental-v1.txt"));
        ASSERT_TRUE(parental.set_pin("1234"));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    model.poll_programme_jobs();
    EXPECT_TRUE(model.programme_jobs().empty());
    EXPECT_TRUE(model.programme_notice().empty());
    model.close();
}
TEST_F(RecordingTest, ChangedInactiveSourceCannotRecordItsOldCachedAccount)
{
    const auto catalog =
        iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Old channel\nhttps://old.invalid/live.ts\n",
                               iptv::CustomSourceId("https://old.invalid/list.m3u"));
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-4.sqlite3", catalog),
              iptv::StoreStatus::ok);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{
            4,  1,  "Changed playlist",          "https://new.invalid/list.m3u", {},
            {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 4;
        job.channel = catalog[0].id;
        job.title = "Old programme";
        job.start = 1000;
        job.end = 1100;
        job.recording = true;
        job.drive = dir + "/usb0";
        ASSERT_TRUE(jobs.save(job));
        job.source = 99;
        job.recording = false;
        ASSERT_TRUE(jobs.save(job));
    }
    host::set_network(false, "");
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    // The drives are scanned and the saved list is read on jobs.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    do
    {
        model.poll_programme_jobs();
        std::this_thread::yield();
    } while (model.programme_jobs()[0].state == 0 && std::chrono::steady_clock::now() < until);
    const auto jobs = model.programme_jobs();
    ASSERT_EQ(jobs.size(), 2u);
    EXPECT_EQ(jobs[0].state, 3);
    EXPECT_EQ(jobs[0].result, "The source changed since this programme was scheduled");
    EXPECT_EQ(jobs[1].state, 3);
    EXPECT_EQ(jobs[1].result, "This source was removed");
    EXPECT_TRUE(model.programme_notice().empty());
    EXPECT_TRUE(fs::is_empty(dir + "/usb0"));
    model.close();
}
// An Off source makes no requests: its recording is skipped, its reminder says to turn it on.
TEST_F(RecordingTest, AnOffSourceRecordsNothingAndItsReminderSaysToTurnItOn)
{
    const std::string url = "https://off.invalid/list.m3u";
    const auto catalog = iptv::ParseExtendedM3u(
        "#EXTM3U\n#EXTINF:-1,Channel\nhttps://off.invalid/live.ts\n", iptv::CustomSourceId(url));
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3", catalog),
              iptv::StoreStatus::ok);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{
            6, 1, "Weekend list", url, {}, {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.set_source_enabled(6, false));
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 6;
        job.channel = catalog[0].id;
        job.title = "Match";
        job.start = 1000;
        job.end = 1100;
        job.recording = true;
        job.drive = dir + "/usb0";
        ASSERT_TRUE(jobs.save(job));
        job.recording = false;
        job.title = "Film";
        ASSERT_TRUE(jobs.save(job));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    (void)model.take_notices();
    model.poll_programme_jobs();
    const auto jobs = model.programme_jobs();
    ASSERT_EQ(jobs.size(), 2u);
    for (const auto &job : jobs)
        if (job.recording)
        {
            EXPECT_EQ(job.state, 3);
            EXPECT_EQ(job.result, "The source is turned off");
        }
        else
            EXPECT_EQ(job.state, 2);
    bool skipped = false, reminded = false;
    for (const auto &notice : model.take_notices())
    {
        const auto text = ptv::notice_text(notice);
        skipped = skipped ||
                  (notice.code == ptv::NoticeCode::recording_skipped_off &&
                   text.title == "Recording skipped" && text.body == "Weekend list is turned off.");
        reminded = reminded || (notice.code == ptv::NoticeCode::programme_starting_off &&
                                text.body == "Film. Turn on Weekend list to watch.");
    }
    EXPECT_TRUE(skipped);
    EXPECT_TRUE(reminded);
    EXPECT_FALSE(model.recording());
    EXPECT_TRUE(fs::is_empty(dir + "/usb0"));
    model.close();
}

TEST_F(RecordingTest, AnAccountsNewAddressStillRecordsButANewPasswordDoesNot)
{
    const iptv::XtreamCredentials account{"https://old.example.invalid", "viewer", "secret"};
    const auto catalog = iptv::ParseExtendedM3u(
        "#EXTM3U\n#EXTINF:-1,Channel\nhttps://old.example.invalid/live/viewer/secret/1.ts\n",
        iptv::XtreamSourceId(account));
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3", catalog),
              iptv::StoreStatus::ok);
    const auto schedule = [&](const char *password)
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{6, 2, "Account", account.server_url, account.username,
                                account.password, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        source.url = "https://new.example.invalid";
        source.password = password;
        ASSERT_TRUE(library.save_source(&source));
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 6;
        job.channel = catalog[0].id;
        job.title = "Programme";
        job.start = 1000;
        job.end = 1100;
        job.recording = true;
        job.drive = dir + "/usb0";
        ASSERT_TRUE(jobs.save(job));
    };
    const auto result = [&]
    {
        ptv::Model model(dir);
        EXPECT_TRUE(opened(model));
        // The other source's list is read, and the drives scanned, on jobs.
        for (int i = 0; i < 2000 && (model.programme_jobs().empty() ||
                                     model.programme_jobs().back().state == 0);
             ++i)
        {
            model.poll_programme_jobs();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto jobs = model.programme_jobs();
        model.close();
        return jobs.empty() ? std::string() : jobs.back().result;
    };
    schedule(account.password.c_str());
    // Past the source check; only the host has no USB drive under /mnt.
    EXPECT_EQ(result(), "The selected USB drive is unavailable");
    fs::remove(dir + "/prosperotv-programmes.sqlite3");
    fs::remove(dir + "/prosperotv-library.sqlite3");
    schedule("changed");
    EXPECT_EQ(result(), "The source changed since this programme was scheduled");
}
} // namespace
