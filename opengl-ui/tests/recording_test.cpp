// ProsperoTV - Real file writes, durable schedules and cancellation regressions.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/diag.hpp"
#include "tv/recording.hpp"
#include "tv/model.hpp"
#include "host_platform.hpp"
#include "iptv_store.h"
#include "iptv_xtream.h"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>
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
        ASSERT_TRUE(model.open());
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
    ASSERT_TRUE(reopened.open());
    reopened.poll_programme_jobs();
    EXPECT_EQ(reopened.programme_notice(), "Program starting: Next show");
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
    ASSERT_TRUE(model.open());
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
    ASSERT_TRUE(model.open());
    model.poll_programme_jobs();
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
        EXPECT_TRUE(model.open());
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
TEST_F(RecordingTest, AnEmptyResultIsSavedAsEmptyText)
{
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(dir + "/jobs.sqlite3"));
    ptv::ProgrammeJob job;
    job.source = 1;
    job.channel = "a";
    job.title = "A title";
    job.start = 1000;
    job.end = 1100;
    ASSERT_TRUE(jobs.save(job));
    EXPECT_TRUE(jobs.finish(job.id, 3, std::string_view{}));
    ASSERT_EQ(jobs.list().size(), 1u);
    EXPECT_EQ(jobs.list()[0].state, 3);
    EXPECT_EQ(jobs.list()[0].result, "");
}

std::vector<std::string> g_lines;
std::mutex g_lines_lock; // workers log too
TEST_F(RecordingTest, AReasonWithoutWordsIsLogged)
{
    const auto before = ptv::diag::set_log(
        [](const char *line)
        {
            const std::lock_guard lock(g_lines_lock);
            g_lines.emplace_back(line);
        });
    ptv::diag::set_enabled(false);
    ptv::Recorder recorder;
    ptv::RecordingInput input;
    input.url = "https://test.invalid/live.ts";
    // One of the app's own first: the screen says it whole.
    std::ofstream(dir + "/usb0/ProsperoTV-1000-6.ts.partial") << "earlier";
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 6));
    wait(recorder);
    EXPECT_EQ(recorder.result(), "Cannot create recording on the USB drive");
    host::set_network(false, "");
    ASSERT_TRUE(recorder.start(input, dir + "/usb0", 1100, 1000, 7));
    wait(recorder);
    EXPECT_FALSE(recorder.succeeded());
    ptv::diag::set_log(before);
    const std::lock_guard lock(g_lines_lock);
    std::vector<std::string> said;
    for (const auto &line : g_lines)
        if (const auto at = line.find("[recording]"); at != line.npos)
            said.push_back(line.substr(at));
    EXPECT_EQ(said, std::vector<std::string>{"[recording] failed: Recording stream failed"});
}

// Typed out: a constant in another one's place would save the wrong reason.
TEST_F(RecordingTest, EachReasonNotToRecordIsSavedAsItself)
{
    const auto catalog =
        iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Channel\nhttps://list.invalid/live.ts\n",
                               iptv::CustomSourceId("https://list.invalid/list.m3u"));
    const auto file = dir + "/prosperotv-programmes.sqlite3";
    const auto cache = dir + "/prosperotv-source-4.sqlite3";
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{4,  1,  "A list", "https://list.invalid/list.m3u",
                                {}, {}, {},       ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        source = {5,  1,  "In use", "https://used.invalid/list.m3u",
                  {}, {}, {},       ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(5)); // the other one is read from its saved list
    }
    const auto results = [&](std::string_view channel, int jobs_wanted, bool hold = false)
    {
        fs::remove(file);
        {
            ptv::ProgrammeJobs jobs;
            EXPECT_TRUE(jobs.open(file));
            for (int i = 0; i < jobs_wanted; ++i)
            {
                ptv::ProgrammeJob job;
                job.source = 4;
                job.channel = channel;
                job.title = "A title";
                job.start = 900 + i * 50;
                job.end = 950 + i * 50;
                job.recording = true;
                job.drive = dir + "/usb0";
                EXPECT_TRUE(jobs.save(job));
            }
        }
        // Both on at once, which the schedule itself does not allow.
        sqlite3 *db = nullptr;
        EXPECT_EQ(sqlite3_open(file.c_str(), &db), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, "UPDATE jobs SET end=1100", nullptr, nullptr, nullptr),
                  SQLITE_OK);
        sqlite3_close(db);
        {
            ptv::Model model(dir);
            model.set_usb_root(dir);
            // Held, the first recording stays running while the second job is looked at.
            const auto held = hold ? host::hold({"iptv-record", "start"}) : 0u;
            EXPECT_TRUE(model.open());
            // The other source's list is read on a job: poll until every job has ended.
            const auto waiting = [&]
            {
                const auto jobs = model.programme_jobs();
                return jobs.empty() || std::any_of(jobs.begin(), jobs.end(),
                                                   [](const auto &job) { return job.state == 0; });
            };
            // The clock moves on, as the jobs are checked once a second.
            for (int i = 0; i < 2000 && waiting(); ++i)
            {
                host::set_unix_time(1000 + i / 100);
                model.poll_programme_jobs();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (hold)
                host::release(held);
            model.close();
            host::set_unix_time(1000);
        }
        std::vector<std::string> saved;
        EXPECT_EQ(sqlite3_open(file.c_str(), &db), SQLITE_OK);
        sqlite3_exec(
            db, "SELECT result FROM jobs ORDER BY id",
            [](void *out, int, char **row, char **)
            {
                static_cast<std::vector<std::string> *>(out)->emplace_back(row[0] ? row[0] : "");
                return 0;
            },
            &saved, nullptr);
        sqlite3_close(db);
        return saved;
    };
    using Saved = std::vector<std::string>;
    EXPECT_EQ(results("gone", 1), Saved{"The source cache is unavailable"});
    ASSERT_EQ(iptv::SaveCatalog(cache, catalog), iptv::StoreStatus::ok);
    EXPECT_EQ(results("gone", 1), Saved{"This source or channel was removed"});
    host::fail_next_thread_start("iptv-record");
    EXPECT_EQ(results(catalog[0].id, 1), Saved{"Recording could not start"});
    const auto both = results(catalog[0].id, 2, true);
    // Whichever one's list is read first records; the other finds it running.
    auto sorted = both;
    std::sort(sorted.begin(), sorted.end());
    EXPECT_EQ(sorted, (Saved{"Another recording is running", "Recording"}));
    {
        ptv::Parental parental;
        ASSERT_TRUE(parental.load(dir + "/prosperotv-parental-v1.txt"));
        ASSERT_TRUE(parental.set_pin("1234"));
    }
    EXPECT_EQ(results(catalog[0].id, 1), Saved{"Parental controls locked this programme"});
}
} // namespace
