// ProsperoTV - Portable backups, interrupted restore and diagnostic privacy.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/backup.hpp"
#include "tv/recording.hpp"
#include "tv/library.hpp"
#include "legacy_library.hpp"
#include "library_140.hpp"
#include "tv/settings.hpp"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace
{
class BackupTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        char pattern[] = "/tmp/prosperotv-backup-XXXXXX";
        root = mkdtemp(pattern);
        config = root + "/config";
        drive = root + "/usb0";
        std::filesystem::create_directory(config);
        std::filesystem::create_directory(drive);
        archive = drive + "/ProsperoTV-backup.sqlite3";
    }
    void TearDown() override
    {
        std::filesystem::remove_all(root);
    }
    static std::string read(const std::string &path)
    {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }
    void edit_archive(const char *sql)
    {
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open(archive.c_str(), &db), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK);
        EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
    }
    std::string root, config, drive, archive, error;
};

TEST_F(BackupTest, RestoresSourcesFoldersSettingsAndBinaryStateWithoutPairingOrCache)
{
    ptv::Settings settings;
    settings.volume = 35;
    settings.hide_failed = true;
    ASSERT_TRUE(ptv::save_settings(config, settings));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(config + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{0,      2,        "Family TV", "https://example.invalid",
                                "user", "secret", {},          ptv::RefreshSchedule::weekly};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(source.id));
        ASSERT_TRUE(library.add_folder("Kids"));
        ASSERT_TRUE(library.put_in_folder("Kids", "channel-2", true));
    }
    const std::string binary("\x01\x00\x02", 3);
    std::ofstream(config + "/iptv-favorites-v1.bin", std::ios::binary)
        .write(binary.data(), binary.size());
    std::ofstream(config + "/phone-pairing-v1.txt") << "private-phone-token";
    std::ofstream(config + "/catalog.sqlite3") << "downloaded catalogue";
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    const auto bytes = read(archive);
    EXPECT_EQ(bytes.find("private-phone-token"), std::string::npos);
    EXPECT_EQ(bytes.find("downloaded catalogue"), std::string::npos);
    settings.volume = 90;
    ASSERT_TRUE(ptv::save_settings(config, settings));
    std::filesystem::remove(config + "/prosperotv-library.sqlite3");
    std::filesystem::remove(config + "/iptv-favorites-v1.bin");
    std::ofstream(config + "/iptv-custom-source-v1.txt") << "added after backup";
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_EQ(ptv::load_settings(config).volume, 35);
    EXPECT_EQ(read(config + "/iptv-favorites-v1.bin"), binary);
    EXPECT_FALSE(std::filesystem::exists(config + "/iptv-custom-source-v1.txt"));
    EXPECT_EQ(read(config + "/phone-pairing-v1.txt"), "private-phone-token");
    ptv::Library library;
    ASSERT_TRUE(library.open(config + "/prosperotv-library.sqlite3"));
    ASSERT_EQ(library.sources().size(), 1u);
    EXPECT_EQ(library.sources()[0].password, "secret");
    EXPECT_EQ(library.sources()[0].schedule, ptv::RefreshSchedule::weekly);
    EXPECT_EQ(library.folder_channels("Kids").count("channel-2"), 1u);
}

TEST_F(BackupTest, AddressesHealthAndIdentityTravelWithTheLibrary)
{
    const auto path = config + "/prosperotv-library.sqlite3";
    ptv::SavedSource panel{0, 2, "Panel", "https://one.example.invalid", "viewer", "secret", {}};
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.save_source(&panel));
        std::vector<ptv::SourceHost> hosts(2);
        hosts[0].url = panel.url;
        hosts[1].url = "https://two.example.invalid";
        hosts[1].enabled = false;
        ASSERT_TRUE(library.save_hosts(panel.id, hosts));
        hosts[0].health = ptv::HostHealth::healthy;
        hosts[0].last_ok = 1800000000;
        ASSERT_TRUE(library.save_host_health(panel.id, hosts[0]));
        // An address edit keeps the identity, which the backup must carry.
        panel.url = "https://moved.example.invalid";
        ASSERT_TRUE(library.save_source(&panel));
    }
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    std::filesystem::remove(path);
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    const auto sources = library.sources();
    ASSERT_EQ(sources.size(), 1u);
    EXPECT_EQ(sources[0].url, "https://moved.example.invalid");
    EXPECT_EQ(sources[0].fingerprint,
              iptv::XtreamSourceId({"https://one.example.invalid", "viewer", "secret"}));
    ASSERT_EQ(sources[0].hosts.size(), 2u);
    EXPECT_EQ(sources[0].hosts[0].url, "https://moved.example.invalid");
    EXPECT_EQ(sources[0].hosts[0].health, ptv::HostHealth::unknown);
    EXPECT_EQ(sources[0].hosts[1].url, "https://two.example.invalid");
    EXPECT_FALSE(sources[0].hosts[1].enabled);
}

// Health of every address and the identity rows come back exactly as saved.
TEST_F(BackupTest, AddressHealthRoundTripsThroughBackupAndRestore)
{
    const auto path = config + "/prosperotv-library.sqlite3";
    ptv::SavedSource panel{0, 2, "Panel", "https://one.example.invalid", "viewer", "secret", {}};
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.save_source(&panel));
        std::vector<ptv::SourceHost> hosts(2);
        hosts[0].url = "https://dead.example.invalid";
        hosts[1].url = panel.url;
        ASSERT_TRUE(library.save_hosts(panel.id, hosts));
        auto stored = library.sources()[0].hosts;
        ASSERT_EQ(stored.size(), 2u);
        stored[0].health = ptv::HostHealth::unhealthy;
        stored[0].last_fail = 1800000100;
        stored[0].last_error = "server name not found";
        stored[0].failures = 3;
        stored[1].health = ptv::HostHealth::healthy;
        stored[1].last_ok = 1800000200;
        ASSERT_TRUE(library.save_host_health(panel.id, stored[0]));
        ASSERT_TRUE(library.save_host_health(panel.id, stored[1]));
    }
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    std::filesystem::remove(path);
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_EQ(legacy::number(path, "SELECT count(*) FROM source_identity"), 1);
    EXPECT_EQ(legacy::number(path, "SELECT count(*) FROM source_hosts"), 2);
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    const auto sources = library.sources();
    ASSERT_EQ(sources.size(), 1u);
    EXPECT_EQ(sources[0].url, "https://dead.example.invalid");
    EXPECT_EQ(sources[0].fingerprint,
              iptv::XtreamSourceId({"https://one.example.invalid", "viewer", "secret"}));
    const auto &hosts = sources[0].hosts;
    ASSERT_EQ(hosts.size(), 2u);
    EXPECT_EQ(hosts[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(hosts[0].last_fail, 1800000100);
    EXPECT_EQ(hosts[0].last_error, "server name not found");
    EXPECT_EQ(hosts[0].failures, 3u);
    EXPECT_EQ(hosts[1].url, "https://one.example.invalid");
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy);
    EXPECT_EQ(hosts[1].last_ok, 1800000200);
}

TEST_F(BackupTest, ABackupFromBeforeStoredIdentitiesRestoresWithItsRecords)
{
    const auto path = config + "/prosperotv-library.sqlite3";
    ASSERT_TRUE(legacy::write_library(path));
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    {
        // Used by this build after the backup: the address and password change.
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        auto sources = library.sources();
        auto xtream = *std::find_if(sources.begin(), sources.end(),
                                    [](const auto &source) { return source.id == 3; });
        xtream.password = "changed";
        ASSERT_TRUE(library.save_source(&xtream));
    }
    EXPECT_EQ(legacy::number(path, "SELECT count(*) FROM resume_items WHERE source=3"), 0);
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_EQ(legacy::number(path, "PRAGMA user_version"), 0);
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    const auto sources = library.sources();
    ASSERT_EQ(sources.size(), 5u);
    EXPECT_EQ(sources[2].fingerprint, legacy::xtream_id());
    EXPECT_EQ(sources[2].password, "secret");
    EXPECT_EQ(sources[2].account.checked_unix, 1800000000);
    EXPECT_EQ(library.unfinished_vod(3, legacy::xtream_id()).size(), 1u);
    for (const char *table :
         {"resume_items", "playback_progress", "guide_timing", "source_guide", "guide_mapping"})
        EXPECT_EQ(legacy::number(path, std::string("SELECT count(*) FROM ") + table), 4) << table;
    EXPECT_EQ(legacy::number(path, "PRAGMA user_version"), 2);
}

// Library v2 adds no file to a backup; a v1 library restored over a v2 one is migrated again.
TEST_F(BackupTest, FileListUnchangedAndV1ArchivesRestore)
{
    const auto path = config + "/prosperotv-library.sqlite3";
    {
        release140::Library old(path);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.save(1, 0, "No source", ""));
        for (const std::int64_t id : {2, 3, 4})
            ASSERT_TRUE(old.save(id, static_cast<int>(id - 1), "Slot", ""));
        ASSERT_TRUE(old.save(5, 1, "Playlist #5", "https://lists.example.invalid/five.m3u"));
    }
    ASSERT_EQ(legacy::number(path, "PRAGMA user_version"), 1);
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    EXPECT_EQ(legacy::number(archive, "SELECT count(*) FROM files"), 10);
    EXPECT_EQ(legacy::number(archive, "SELECT count(*) FROM files WHERE name LIKE '%.lists%' OR "
                                      "name LIKE '%groups%' OR name LIKE '%art%'"),
              0);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(path));
        ASSERT_TRUE(library.set_source_enabled(5, false));
    }
    ASSERT_EQ(legacy::number(path, "PRAGMA user_version"), 2);
    // A v2 library backs up the same files.
    const auto second = drive + "/second.sqlite3";
    ASSERT_TRUE(ptv::backup_settings(config, second, error)) << error;
    EXPECT_EQ(legacy::number(second, "SELECT count(*) FROM files"), 10);
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_EQ(legacy::number(path, "PRAGMA user_version"), 1);
    ptv::Library library;
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(legacy::number(path, "PRAGMA user_version"), 2);
    const auto prefs = library.source_prefs();
    ASSERT_EQ(prefs.size(), 5u);
    EXPECT_TRUE(
        std::all_of(prefs.begin(), prefs.end(), [](const auto &row) { return row.enabled; }));
}

TEST_F(BackupTest, RejectsIncompleteOrChangedArchivesBeforeAlteringSettings)
{
    const auto settings = config + "/prosperotv-interface-v1.txt";
    std::ofstream(settings) << "original settings";
    for (const auto *sql :
         {"UPDATE files SET crc=crc+1 WHERE name='prosperotv-interface-v1.txt'",
          "DELETE FROM files WHERE name='iptv-history-v1.bin'",
          "UPDATE files SET name='unexpected.txt' WHERE name='iptv-history-v1.bin'",
          "UPDATE files SET present='invalid' WHERE name='iptv-history-v1.bin'"})
    {
        ASSERT_TRUE(ptv::backup_settings(config, archive, error));
        edit_archive(sql);
        std::ofstream(settings) << "current settings";
        EXPECT_FALSE(ptv::restore_settings(config, archive, error));
        EXPECT_EQ(read(settings), "current settings");
        EXPECT_FALSE(std::filesystem::exists(config + "/prosperotv-restore-journal.sqlite3"));
    }
}

TEST_F(BackupTest, RecoversInterruptedRestoreAndRefusesLinkedDestinations)
{
    const auto settings = config + "/prosperotv-interface-v1.txt";
    const auto journal = config + "/prosperotv-restore-journal.sqlite3";
    std::ofstream(settings) << "before restore";
    ASSERT_TRUE(ptv::backup_settings(config, journal, error));
    std::ofstream(settings) << "half restored";
    std::ofstream(config + "/iptv-history-v1.bin") << "partial history";
    ASSERT_TRUE(ptv::recover_settings(config, error)) << error;
    EXPECT_EQ(read(settings), "before restore");
    EXPECT_FALSE(std::filesystem::exists(config + "/iptv-history-v1.bin"));
    EXPECT_FALSE(std::filesystem::exists(journal));
    ASSERT_TRUE(ptv::backup_settings(config, archive, error));
    std::filesystem::remove(settings);
    const auto unrelated = root + "/unrelated.txt";
    std::ofstream(unrelated) << "leave alone";
    std::filesystem::create_symlink(unrelated, settings);
    EXPECT_FALSE(ptv::restore_settings(config, archive, error));
    EXPECT_EQ(read(unrelated), "leave alone");
    EXPECT_FALSE(ptv::backup_settings(config, archive, error));
}

TEST_F(BackupTest, KeepsJournalWhenRollbackFailsAndRecoversOnRetry)
{
    const auto settings = config + "/prosperotv-interface-v1.txt";
    const auto library = config + "/prosperotv-library.sqlite3";
    const auto journal = config + "/prosperotv-restore-journal.sqlite3";
    std::ofstream(settings) << "backed up settings";
    std::ofstream(library) << "backed up library";
    ASSERT_TRUE(ptv::backup_settings(config, archive, error));
    std::ofstream(settings) << "current settings";
    std::ofstream(library) << "current library";
    // Block the second replacement after the first file has been restored.
    // The same obstruction prevents rollback from completing.
    std::filesystem::create_directory(library + ".restore-tmp");
    EXPECT_FALSE(ptv::restore_settings(config, archive, error));
    EXPECT_TRUE(std::filesystem::exists(journal));
    EXPECT_FALSE(ptv::recover_settings(config, error));
    EXPECT_TRUE(std::filesystem::exists(journal));
    std::filesystem::remove(library + ".restore-tmp");
    ASSERT_TRUE(ptv::recover_settings(config, error)) << error;
    EXPECT_EQ(read(settings), "current settings");
    EXPECT_EQ(read(library), "current library");
    EXPECT_FALSE(std::filesystem::exists(journal));
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_EQ(read(settings), "backed up settings");
    EXPECT_EQ(read(library), "backed up library");
}

TEST_F(BackupTest, ReportsKeepUsefulNumericEvidenceAndExcludeProviderDetails)
{
    auto report = ptv::failure_report(
        "stream_state=7\ncoded=1920x1080\nvisible=bad\nresult=999\n"
        "native_result=-125\ndecoder_output_error=0x123a\ncodec=deadbeef\n"
        "crash_signal=11\ncrash_code=-6\ncrash_phase=2\ncrash_stack=SECRET\n"
        "channel=PRIVATE\nurl=https://provider.invalid/user/password\nplayback_error=SECRET\n",
        "01.000.030", 123456, -4, 3);
    EXPECT_NE(report.find("result=-4\n"), std::string::npos);
    EXPECT_NE(report.find("native_result=-125\n"), std::string::npos);
    EXPECT_NE(report.find("crash_signal=11\ncrash_code=-6\ncrash_phase=2\n"), std::string::npos);
    EXPECT_NE(report.find("coded=1920x1080\n"), std::string::npos);
    EXPECT_EQ(report.find("999"), std::string::npos);
    EXPECT_EQ(report.find("deadbeef"), std::string::npos);
    EXPECT_EQ(report.find("PRIVATE"), std::string::npos);
    EXPECT_EQ(report.find("SECRET"), std::string::npos);
    EXPECT_EQ(report.find("provider"), std::string::npos);
    EXPECT_FALSE(ptv::export_failure_report(config, drive + "/report.txt", error));
    std::ofstream(config + "/prosperotv-last-failure.txt") << report << "url=SECRET\n";
    ASSERT_TRUE(ptv::export_failure_report(config, drive + "/report.txt", error));
    EXPECT_EQ(read(drive + "/report.txt"), report);
}

TEST_F(BackupTest, FindsMultipleUsbMountsAndSkipsLinks)
{
    std::filesystem::create_directory(root + "/usb2");
    std::filesystem::create_directory_symlink(drive, root + "/usb1");
    EXPECT_EQ(ptv::usb_drives(root), (std::vector<std::string>{drive, root + "/usb2"}));
}
} // namespace

TEST_F(BackupTest, ProgrammeJobsRoundTripAndVersionOneRestoresClearNewerSchedules)
{
    const auto jobs_path = config + "/prosperotv-programmes.sqlite3";
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(jobs_path));
    ptv::ProgrammeJob job;
    job.source = 1;
    job.channel = "channel-1";
    job.title = "Saved reminder";
    job.start = 100;
    job.end = 200;
    ASSERT_TRUE(jobs.save(job));
    ASSERT_TRUE(jobs.close());
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    std::filesystem::remove(jobs_path);
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    ASSERT_TRUE(jobs.open(jobs_path));
    ASSERT_EQ(jobs.list().size(), 1u);
    EXPECT_EQ(jobs.list()[0].title, "Saved reminder");
    ASSERT_TRUE(jobs.close());
    edit_archive(
        "DELETE FROM files WHERE name='prosperotv-programmes.sqlite3'; PRAGMA user_version=1;");
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_FALSE(std::filesystem::exists(jobs_path));
    ASSERT_TRUE(jobs.open(jobs_path));
    EXPECT_TRUE(jobs.list().empty());
}
