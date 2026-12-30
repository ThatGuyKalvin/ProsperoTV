// ProsperoTV - The English the app saves keeps its bytes, and shows in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "legacy_library.hpp"
#include "tv/channel_text.hpp"
#include "tv/i18n.hpp"
#include "tv/library.hpp"
#include "tv/locale_format.hpp"
#include "tv/model.hpp"
#include "tv/persisted_text.hpp"
#include "tv/recording.hpp"
#include "tv/search_sheet.hpp"
#include "tv/source_hosts.hpp"
#include "tv/status_text.hpp"
#include "tv/title_text.hpp"
#include "tv/vod.hpp"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace
{
using Outcome = ptv::RecordingOutcome;
using Host = ptv::HostErrorCode;
using iptv::http::Status;

// Typed out from what released builds wrote, never from persisted_keys.hpp.
struct FrozenResult
{
    int state;
    const char *saved;
    Outcome outcome;
};
constexpr FrozenResult kResults[] = {
    {4, "Stopping recording", Outcome::stopping},
    {3, "Missed while the app was closed", Outcome::missed},
    {3, "Interrupted when the app closed", Outcome::interrupted},
    {3, "Parental controls locked this programme", Outcome::parental_locked},
    {3, "This source was removed", Outcome::source_removed},
    {2, "Reminder shown", Outcome::reminder_shown},
    {3, "Another recording is running", Outcome::another_recording},
    {3, "The source cache is unavailable", Outcome::cache_unavailable},
    {3, "The source changed since this programme was scheduled", Outcome::source_changed},
    {3, "This source or channel was removed", Outcome::channel_removed},
    {3, "The selected USB drive is unavailable", Outcome::drive_unavailable},
    {1, "Recording", Outcome::recording},
    {3, "Recording could not start", Outcome::not_started},
    {3, "Cannot create recording on the USB drive", Outcome::no_file},
    {3, "The portal recording address could not be resolved", Outcome::portal_unresolved},
    {3, "USB recording stopped: drive disconnected, full, or file size limit reached",
     Outcome::drive_stopped},
    {3, "Recording failed; a partial file was retained", Outcome::partial_kept},
    {3, "Recording network initialization failed", Outcome::network_failed},
    {3, "The recording stream could not be opened", Outcome::stream_not_opened},
    {3, "The recording stream returned no media", Outcome::stream_empty},
    {3, "The stream or USB recording write failed", Outcome::write_failed},
    {3, "This stream format cannot be recorded", Outcome::format_unsupported},
    {3, "The stream ended before the recording finished", Outcome::stream_ended},
    {3, "This HLS video could not be read.", Outcome::stream_not_opened},
    {3, "This MP4 or Matroska video could not be read.", Outcome::stream_not_opened},
    {3, "This video needs an H.264 or HEVC video track.", Outcome::format_unsupported},
    {3, "This video's resolution is not supported.", Outcome::format_unsupported},
    {3, "This video needs VP9 profile 0.", Outcome::format_unsupported},
    {3, "This video's timestamps are not supported.", Outcome::format_unsupported},
    {3, "This VP9 video packet is not supported.", Outcome::format_unsupported},
    {3, "The video download ended unexpectedly.", Outcome::stream_ended},
};

struct FrozenHost
{
    const char *saved;
    Host code;
    int number;
    iptv::http::FetchResult written; // what the network says for it
    bool shape_ok = true;
};
const FrozenHost kHosts[] = {
    {"empty answer", Host::empty_answer, 0, {Status::ok, 0, 200, 0}, false},
    {"not a server answer", Host::not_a_server, 0, {Status::ok, 9, 200, 0}, false},
    {"server name not found", Host::name_not_found, 0, {Status::request_failed, 0, 0, -10006}},
    {"connection refused", Host::connection_refused, 0, {Status::request_failed, 0, 0, -10007}},
    {"timed out", Host::timed_out, 0, {Status::request_failed, 0, 0, -10028}},
    {"timed out", Host::timed_out, 0, {Status::deadline_exceeded, 0, 0, 0}},
    {"secure connection failed", Host::secure_failed, 0, {Status::request_failed, 0, 0, -10060}},
    {"secure connection failed", Host::secure_failed, 0, {Status::request_failed, 0, 0, -10035}},
    {"connection refused", Host::connection_refused, 0, {Status::request_failed, 0, 0, -1}},
    {"connection dropped", Host::dropped, 0, {Status::read_failed, 0, 0, 0}},
    {"redirect loop", Host::redirect_loop, 0, {Status::redirect_error, 0, 0, 0}},
    {"server error 503", Host::server_error, 503, {Status::http_status_error, 0, 503, 0}},
    {"not found (404)", Host::not_found, 404, {Status::http_status_error, 0, 404, 0}},
    {"not found (405)", Host::not_found, 405, {Status::http_status_error, 0, 405, 0}},
    {"Refused (401)", Host::request_refused, 401, {Status::http_status_error, 0, 401, 0}},
    {"connection failed (-10099)",
     Host::connection_failed,
     -10099,
     {Status::request_failed, 0, 0, -10099}},
};

struct FrozenName
{
    std::int64_t id;
    int kind;
    const char *name, *german;
};
constexpr FrozenName kNames[] = {
    {1, 0, "No source", "Keine Quelle"},
    {2, 1, "Custom playlist", nullptr},
    {3, 2, "Xtream Codes account", nullptr},
    {4, 3, "MAC-code portal", "Portal mit MAC-Code"},
    {7, 1, "Playlist #7", "Wiedergabeliste #7"},
    {8, 2, "Xtream account #8", "Xtream-Konto #8"},
    {9, 3, "MAC-code portal #9", "Portal mit MAC-Code #9"},
    {10, 4, "HDHomeRun #10", "HDHomeRun #10"},
    {11, 5, "Tvheadend #11", "Tvheadend #11"},
};

class PersistedText : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char pattern[] = "/tmp/prosperotv-saved-XXXXXX";
        dir = mkdtemp(pattern);
        ptv::set_console_language(1);
    }
    void TearDown() override
    {
        ptv::set_console_language(1);
        std::filesystem::remove_all(dir);
    }
    static void run(const std::string &path, const std::string &sql)
    {
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
        char *error = nullptr;
        EXPECT_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error), SQLITE_OK) << error;
        sqlite3_free(error);
        sqlite3_close(db);
    }
    // The first column of every row, as the file has it.
    static std::vector<std::string> column(const std::string &path, const char *sql)
    {
        std::vector<std::string> values;
        sqlite3 *db = nullptr;
        EXPECT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
        const auto take = [](void *out, int, char **row, char **)
        {
            static_cast<std::vector<std::string> *>(out)->emplace_back(row[0] ? row[0] : "");
            return 0;
        };
        EXPECT_EQ(sqlite3_exec(db, sql, take, &values, nullptr), SQLITE_OK);
        sqlite3_close(db);
        return values;
    }
    std::string dir;
};
using HostError = PersistedText;

iptv::ChannelView episode(std::string_view id, std::string_view group, std::string_view name,
                          unsigned line)
{
    iptv::ChannelView item{};
    item.id = id;
    item.tvg_id = "202";
    item.group_title = group;
    item.name = name;
    item.source_line = line;
    return item;
}
constexpr const char *kAccountId = "vod:0123456789abcdef:2:202";

TEST_F(PersistedText, EveryFrozenKeyMapsToACode)
{
    std::set<Outcome> outcomes{Outcome::unknown};
    for (const auto &row : kResults)
    {
        EXPECT_EQ(ptv::outcome_of(row.saved), row.outcome) << row.saved;
        outcomes.insert(row.outcome);
    }
    EXPECT_EQ(outcomes.size(), static_cast<std::size_t>(Outcome::count));
    std::set<Host> hosts{Host::unknown};
    for (const auto &row : kHosts)
    {
        const auto error = ptv::host_error_of(row.saved);
        EXPECT_EQ(error.code, row.code) << row.saved;
        EXPECT_EQ(error.number, row.number) << row.saved;
        hosts.insert(row.code);
    }
    EXPECT_EQ(ptv::host_error_of("Sign-in refused").code, Host::sign_in_refused);
    EXPECT_EQ(ptv::host_error_of("failed (3)").code, Host::failed);
    hosts.insert({Host::sign_in_refused, Host::failed});
    EXPECT_EQ(hosts.size(), static_cast<std::size_t>(Host::count));
    // Each has words, and in German too.
    for (const auto &row : kResults)
    {
        ptv::set_console_language(1);
        const auto english = ptv::job_result_text(row.state, row.saved);
        ptv::set_console_language(4);
        const auto german = ptv::job_result_text(row.state, row.saved);
        EXPECT_FALSE(english.empty()) << row.saved;
        EXPECT_NE(german, english) << row.saved;
    }
    for (const auto &row : kHosts)
    {
        ptv::set_console_language(1);
        const auto english = ptv::host_error_text(row.saved);
        ptv::set_console_language(4);
        EXPECT_FALSE(english.empty()) << row.saved;
        EXPECT_NE(ptv::host_error_text(row.saved), english) << row.saved;
    }
    for (const auto &row : kNames)
    {
        const auto shown = ptv::source_display_name(row.id, row.kind, row.name);
        if (row.german)
            EXPECT_EQ(shown, row.german);
        else
            EXPECT_NE(shown, row.name);
    }
}

TEST_F(PersistedText, WhatIsSavedIsByteIdentical)
{
    ptv::set_console_language(4); // the interface's language never reaches what is saved
    for (const auto &row : kHosts)
        EXPECT_EQ(ptv::failure_text(row.written, row.shape_ok), row.saved);
    EXPECT_EQ(ptv::failure_text({Status::cancelled, 0, 0, 0}), "failed (12)");

    const auto path = dir + "/library.sqlite3";
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    std::vector<std::string> expected;
    for (const auto &row : kNames)
    {
        if (row.id > 4)
            run(path, "UPDATE source_id_sequence SET last_id=" + std::to_string(row.id - 1));
        ptv::SavedSource source;
        source.id = row.id > 4 ? 0 : row.id;
        source.kind = row.kind;
        source.url = "https://address" + std::to_string(row.id) + ".invalid/list";
        source.username = "viewer";
        source.password = "secret";
        source.mac = "00:1A:79:00:00:01";
        ASSERT_TRUE(library.save_source(&source)) << row.name;
        ASSERT_EQ(source.id, row.id);
        expected.emplace_back(row.name);
    }
    EXPECT_EQ(column(path, "SELECT name FROM sources ORDER BY id"), expected);

    const auto jobs_path = dir + "/jobs.sqlite3";
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(jobs_path));
        ptv::ProgrammeJob job;
        job.source = 1;
        job.channel = "one";
        job.title = "A title";
        job.start = 1000;
        job.end = 2000;
        ASSERT_TRUE(jobs.save(job));
        ASSERT_TRUE(jobs.finish(job.id, 1, "Recording"));
    }
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(jobs_path));
    EXPECT_EQ(column(jobs_path, "SELECT result FROM jobs"),
              std::vector<std::string>{"Interrupted when the app closed"});
}

TEST_F(PersistedText, RowsAnOlderBuildWroteStillRead)
{
    ptv::set_console_language(4);
    const auto path = dir + "/library.sqlite3";
    run(path, std::string(kLegacyLibrarySchema) +
                  "INSERT INTO sources VALUES(7,1,'Playlist "
                  "#7','https://a.invalid/list','','','',0);"
                  "INSERT INTO sources VALUES(8,2,'Den "
                  "#8','https://b.invalid','viewer','secret','',0);");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_EQ(library.sources().size(), 2u);
        EXPECT_EQ(library.sources()[0].name, "Playlist #7");
        EXPECT_EQ(ptv::source_display_name(library.sources()[0]), "Wiedergabeliste #7");
        EXPECT_EQ(ptv::source_display_name(library.sources()[1]), "Den #8");
    }
    EXPECT_EQ(column(path, "SELECT name FROM sources ORDER BY id"),
              (std::vector<std::string>{"Playlist #7", "Den #8"}));

    const auto jobs_path = dir + "/jobs.sqlite3";
    run(jobs_path,
        "CREATE TABLE IF NOT EXISTS jobs(id INTEGER PRIMARY KEY AUTOINCREMENT,source INTEGER NOT "
        "NULL,channel TEXT NOT NULL,title TEXT NOT NULL,start INTEGER NOT NULL,end INTEGER NOT "
        "NULL,drive TEXT NOT NULL,recording INTEGER NOT NULL,state INTEGER NOT NULL DEFAULT "
        "0,result TEXT NOT NULL DEFAULT '');"
        "INSERT INTO jobs VALUES(1,1,'one','A',10,20,'',1,3,'Parental controls locked this "
        "programme');"
        "INSERT INTO jobs VALUES(2,1,'one','B',30,40,'/mnt/usb0',1,2,"
        "'/mnt/usb0/ProsperoTV-30-2.ts');");
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(jobs_path));
    const auto rows = jobs.list();
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].result, "Parental controls locked this programme");
    ptv::set_console_language(1);
    EXPECT_EQ(ptv::job_result_text(rows[0].state, rows[0].result),
              "Parental controls locked this program");
    EXPECT_EQ(ptv::job_result_text(rows[1].state, rows[1].result), "Recorded: ProsperoTV-30-2.ts");
}

TEST_F(PersistedText, APathIsNeverTranslated)
{
    ptv::set_console_language(4);
    // Files named like texts of the interface, and like results.
    EXPECT_EQ(ptv::job_result_text(2, "/mnt/usb0/Settings"), "Aufgenommen: Settings");
    EXPECT_EQ(ptv::job_result_text(2, "Settings"), "Aufgenommen: Settings");
    EXPECT_EQ(ptv::job_result_text(2, "Recording"), "Aufgenommen: Recording");
    ptv::Notice notice;
    notice.code = ptv::NoticeCode::recording_saved;
    notice.args = {"/mnt/usb0/Settings"};
    EXPECT_EQ(ptv::notice_text(notice).body, "Settings");
    ptv::set_interface_language(8);
    const auto shown = ptv::job_result_text(2, "/mnt/usb0/show.ts");
    EXPECT_NE(shown.find(ptv::locale::isolate("show.ts")), std::string::npos);
    EXPECT_NE(ptv::locale::isolate("show.ts"), "show.ts");
    ptv::set_interface_language(0);
}

TEST_F(PersistedText, AnUnknownStoredTextShowsAsGenericFailure)
{
    for (const char *saved : {"Another build's words", "/mnt/usb0/show.ts",
                              "Parental controls locked this program", "missed while the app"})
        EXPECT_EQ(ptv::job_result_text(3, saved), "Recording failed") << saved;
    EXPECT_EQ(ptv::job_result_text(0, ""), "");
    EXPECT_EQ(ptv::host_error_text("Another build's words"), "Couldn't reach the server");
    EXPECT_EQ(ptv::host_error_text(""), "");
    EXPECT_EQ(ptv::host_error_text("Sign-in refused"), "Couldn't sign in");
    EXPECT_EQ(ptv::host_error_text("Refused (401)"), "Couldn't sign in");
    EXPECT_EQ(ptv::host_error_text("Refused (403)"), "The server refused the request");
    EXPECT_EQ(ptv::host_error_text("Refused (429)"), "The server refused the request");
    EXPECT_EQ(ptv::host_error_text("connection failed (-10099)"), "The connection failed");
}

TEST_F(PersistedText, DefaultNamePatternNeedsTheRowsOwnId)
{
    ptv::set_console_language(4);
    EXPECT_EQ(ptv::source_display_name(7, 1, "Playlist #7"), "Wiedergabeliste #7");
    const struct
    {
        std::int64_t id;
        int kind;
        const char *name;
    } own[] = {{9, 1, "Playlist #7"},  {7, 2, "Playlist #7"},     {7, 1, "Playlist #07"},
               {7, 1, "Playlist # 7"}, {7, 1, "Playlist #7 "},    {7, 1, "playlist #7"},
               {7, 1, "Playlist"},     {7, 1, "Custom playlist"}, {7, 0, " #7"},
               {0, 1, "Playlist #0"},  {7, 9, "Playlist #7"},     {7, -1, "Playlist #7"},
               {7, 1, "Settings"},     {3, 2, "MAC-code portal"}};
    for (const auto &row : own)
        EXPECT_EQ(ptv::source_display_name(row.id, row.kind, row.name), row.name);
    // The model's lines word it the same way.
    EXPECT_EQ(ptv::status_text(ptv::say(ptv::ModelStatus::saved_source, {"Playlist #7", "7", "1"})),
              "Wiedergabeliste #7");
    EXPECT_NE(ptv::status_text(
                  ptv::say(ptv::ModelStatus::already_saved, {},
                           {ptv::say(ptv::ModelStatus::saved_source, {"Playlist #7", "7", "1"})}))
                  .find("Wiedergabeliste #7"),
              std::string::npos);
}

// "#7" as one value: outside the isolate, right-to-left text draws it as "7#".
TEST_F(PersistedText, ADefaultNamesNumberKeepsItsSignInRtl)
{
    for (const unsigned language : {8u, 9u})
    {
        ptv::set_interface_language(language);
        for (const auto &[kind, name] :
             {std::pair{1, "Playlist #7"}, {2, "Xtream account #7"}, {3, "MAC-code portal #7"}})
        {
            const auto shown = ptv::source_display_name(7, kind, name);
            EXPECT_TRUE(shown.ends_with(" " + ptv::locale::isolate("#7"))) << shown;
        }
    }
    ptv::set_interface_language(0);
}

TEST_F(PersistedText, AnAccountsOtherGroupIsWorded)
{
    ptv::set_console_language(4);
    EXPECT_EQ(ptv::group_text("vod:0123456789abcdef:0:10", "Other"), "Sonstige");
    EXPECT_EQ(ptv::group_text("vod:0123456789abcdef:0:10", "Others"), "Others");
    EXPECT_EQ(ptv::group_text("m3u:abc", "Other"), "Other"); // a playlist's own
    ptv::Model::SearchResult result;
    result.kind = ptv::Model::SearchResult::Kind::movie;
    result.id = "vod:0123456789abcdef:0:10";
    result.detail = "Other";
    EXPECT_EQ(ptv::search_result_line(result), "Sonstige");
}

TEST_F(HostError, PatternsParseOnlyWhenExact)
{
    EXPECT_EQ(ptv::host_error_of("server error 503").number, 503);
    EXPECT_EQ(ptv::host_error_of("connection failed (-10099)").number, -10099);
    for (const char *near :
         {"server error", "server error ", "server error 503 ", "server error  503",
          "server error 0503", "server error +503", "server error 503x", "Server error 503",
          "server error 99999999999", "not found ()", "not found (404", "not found (404))",
          "not found (4 4)", "Refused 401", "refused (401)", "connection failed (--1)",
          "failed (-0)", "Timed out", "timed out."})
        EXPECT_EQ(ptv::host_error_of(near).code, Host::unknown) << near;
}

TEST_F(PersistedText, AnAccountsSeasonsAndEpisodesAreWorded)
{
    ptv::set_console_language(4);
    const auto item = episode(kAccountId, "Season 2", "Episode 2 · Earlier", 200002);
    EXPECT_EQ(ptv::season_text(item), "Staffel 2");
    EXPECT_EQ(ptv::episode_text(item), "Folge 2 · Earlier");
    EXPECT_EQ(ptv::saved_season_text("Season 2", true), "Staffel 2");
    EXPECT_EQ(ptv::saved_episode_text("Episode 2 · Earlier", true), "Folge 2 · Earlier");
    EXPECT_EQ(ptv::saved_episode_text("A / show / Episode 2 · Earlier", true),
              "A / show / Folge 2 · Earlier");
}

TEST_F(PersistedText, AProvidersOwnSeasonAndEpisodeStay)
{
    ptv::set_console_language(4);
    // A playlist's, and an account's whose number is not the row's.
    for (const auto &item :
         {episode("m3u:abc", "Season 2", "Episode 2 · Earlier", 200002),
          episode("vod:0123456789abcdef:0:202", "Season 2", "Episode 2 · Earlier", 200002),
          episode(kAccountId, "Season 2", "Episode 2 · Earlier", 300003),
          episode(kAccountId, "Season 02", "Episode 2: Earlier", 200002)})
    {
        EXPECT_EQ(ptv::season_text(item), "");
        EXPECT_EQ(ptv::episode_text(item), item.name);
    }
    EXPECT_EQ(ptv::saved_season_text("Season 2", false), "Season 2");
    EXPECT_EQ(ptv::saved_episode_text("Episode 2 · Earlier", false), "Episode 2 · Earlier");
    for (const char *name : {"Season", "Season two", "Season 02", "Season 2 extra"})
        EXPECT_EQ(ptv::saved_season_text(name, true), name);
}

TEST_F(PersistedText, OnlyWhatTheProviderLeftOutIsWorded)
{
    iptv::ChannelView channel{};
    channel.name = " ";
    ptv::set_console_language(4);
    EXPECT_EQ(ptv::channel_text(channel), "Sender ohne Namen");
    EXPECT_EQ(ptv::category_text(channel), "Ohne Kategorie");
    EXPECT_EQ(ptv::place_text(channel).rfind("Welt", 0), 0u);
    // The lists sort by these.
    EXPECT_EQ(ptv::display_name(channel), "Unnamed channel");
    EXPECT_EQ(ptv::category_of(channel), "Uncategorized");
    channel.name = "Unnamed channel";
    channel.group_title = "Uncategorized";
    channel.tvg_country = "World";
    EXPECT_EQ(ptv::channel_text(channel), "Unnamed channel");
    EXPECT_EQ(ptv::category_text(channel), "Uncategorized");
    EXPECT_EQ(ptv::place_text(channel).rfind("World", 0), 0u);
}
} // namespace
