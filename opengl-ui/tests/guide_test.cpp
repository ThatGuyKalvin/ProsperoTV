// ProsperoTV - Programme parsing, storage and provider playback regressions.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/guide.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/guide_sheet.hpp"
#include "tv/sources_screen.hpp"
#include "tv/model.hpp"
#include "tv/playback_osd.hpp"
#include "tv/status_text.hpp"
#include "core/save_file.hpp"
#include "iptv_input.h"
#include <png.h>
#include "host_platform.hpp"
#include "iptv_store.h"
#include "iptv_xtream.h"
#include "typing.hpp"
#include <gtest/gtest.h>
#include <zlib.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <cstdlib>

namespace
{
// Runs a row of the focused source's menu on Sources: Triangle, Down, Cross.
void run_source_menu(ptv::SourcesScreen &screen, hui::ui::Feedback &feedback, int row)
{
    hui::InputFrame input;
    input.pressed = hui::action_bit(hui::Action::north);
    screen.handle(input, feedback);
    input = {};
    input.nav = hui::Direction::down;
    for (int i = 0; i < row; ++i)
        screen.handle(input, feedback);
    input = {};
    input.pressed = hui::action_bit(hui::Action::confirm);
    screen.handle(input, feedback);
}

constexpr char kPlaylist[] =
    "#EXTM3U x-tvg-url=\"https://guide.invalid/guide.xml.gz\" catchup=\"default\" "
    "catchup-days=\"7\"\n"
    "#EXTINF:-1 tvg-id=\"station\" "
    "catchup-source=\"https://archive.invalid/stream?start={utc}&end={utcend}\" group-title=\"US / "
    "Sports / Football\",Sports One\n"
    "https://live.invalid/one.m3u8\n"
    "#EXTINF:-1 tvg-name=\"News Two\" group-title=\"US / News\",News "
    "Two\nhttps://live.invalid/two.ts\n";
constexpr char kXml[] =
    "<?xml version=\"1.0\"?><!DOCTYPE tv SYSTEM \"xmltv.dtd\"><tv>"
    "<channel id=\"news\"><display-name>News Two</display-name></channel>"
    "<programme channel=\"station\" start=\"20261008170000 +0100\" stop=\"20261008170000 "
    "+0000\"><title>Football &amp; friends</title><desc>Live from the stadium</desc></programme>"
    "<programme channel=\"station\" start=\"20261008170000 +0000\" stop=\"20261008180000 "
    "+0000\"><title><![CDATA[Post-match <analysis>]]></title></programme>"
    "<programme channel=\"station\" start=\"20261008150000 +0000\" stop=\"20261008160000 "
    "+0000\"><title>Previous match</title></programme>"
    "<programme channel=\"news\" start=\"20261008160000 "
    "+0000\"><title>Headlines</title></programme>"
    "<programme channel=\"news\" start=\"20261008170000 +0000\"><title>Weather</title></programme>"
    "<programme channel=\"unknown\" start=\"20261008160000 +0000\" stop=\"20261008170000 "
    "+0000\"><title>Not in our list</title></programme>"
    "</tv>";

class GuideTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-guide-XXXXXX";
        dir = mkdtemp(pattern);
        catalog = iptv::ParseExtendedM3u(kPlaylist, 42);
        now = ptv::xmltv_time("20261008163000 +0000");
        host::set_unix_time(static_cast<std::uint64_t>(now));
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir);
    }
    void parse(ptv::Guide &guide, std::string_view xml = kXml)
    {
        ptv::XmltvReader reader(catalog, now, guide);
        for (const char &c : xml)
            ASSERT_TRUE(reader.feed({&c, 1}));
        ASSERT_TRUE(reader.finish());
    }
    static void settle(ptv::Model &model)
    {
        for (int i = 0; i < 600; ++i)
        {
            model.poll();
            if (!model.refreshing() && !model.guide_refreshing() && !model.reading())
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        FAIL() << "Guide worker did not finish";
    }
    // Until the saved guide's job has been taken in; a download may follow.
    static void read_saved(ptv::Model &model)
    {
        for (int i = 0; i < 600 && model.guide().count() == 0; ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    iptv::Catalog catalog;
    std::string dir;
    std::int64_t now = 0;
};

TEST_F(GuideTest, ReminderNoticeTranslatesLabelsButPreservesProviderTitleAndStoredStatus)
{
    struct ResetLanguage
    {
        ~ResetLanguage()
        {
            ptv::set_console_language(1);
        }
    } reset;
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    ptv::set_console_language(2);
    ASSERT_STRNE(ptv::tr("Program starting"), "Program starting");
    // The provider title deliberately matches a known interface translation key.
    ASSERT_TRUE(model.schedule_programme(0, {now - 5, now + 120, "Settings", {}, {}}, false));
    EXPECT_EQ(model.programme_notice(), std::string(ptv::tr("Program starting")) + ": Settings");
    const auto jobs = model.programme_jobs();
    ASSERT_EQ(jobs.size(), 1u);
    EXPECT_EQ(jobs[0].title, "Settings");
    EXPECT_EQ(jobs[0].result, "Reminder shown");
    EXPECT_STRNE(ptv::tr(jobs[0].result.c_str()), "Reminder shown");
    model.close();
}

TEST_F(GuideTest, UnifiedSearchFindsFutureAndPastTitlesAndHonoursHiddenChannels)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    auto rows = model.search_results("match");
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].kind, ptv::Model::SearchResult::Kind::programme);
    EXPECT_NE(rows[0].programme_start, rows[1].programme_start);
    EXPECT_FALSE(model.search_results("Sports One").empty());
    model.report_watch(rows[0].id);
    const auto home = model.home_items();
    ASSERT_EQ(home[2].size(), 1u);
    EXPECT_EQ(home[2][0].detail, "Football & friends");
    const auto revision = model.revision();
    model.poll();
    EXPECT_EQ(model.revision(), revision);
    host::set_unix_time(static_cast<std::uint64_t>(now + 45 * 60));
    model.poll();
    EXPECT_GT(model.revision(), revision);
    EXPECT_EQ(model.home_items()[2][0].detail, "Post-match <analysis>");
    ASSERT_TRUE(model.hide_category("US / Sports", true));
    EXPECT_TRUE(model.search_results("match").empty());
    EXPECT_TRUE(model.search_results("Sports One").empty());
    EXPECT_TRUE(model.home_items()[2].empty());
    EXPECT_EQ(model.search_results("Weather").size(), 1u);
    model.close();
}

TEST_F(GuideTest, PlaybackBannerUsesMappedGuideIdsAndUpdatesOnProgrammeChange)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    model.set_query("Sports One");
    ASSERT_EQ(model.visible_count(), 1u);
    ASSERT_TRUE(model.play(model.visible(0)));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    model.clear_filters();
    model.close();
    ptv::PlaybackOsd osd(model, request);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(osd.load_fonts(std::getenv("KIT_FONTS")));
    std::vector<std::uint8_t> video(1920 * 1088 * 3 / 2, 100);
    const auto capture = [&](const char *suffix)
    {
        if (const char *prefix = std::getenv("PTV_OSD_CAPTURE"))
        {
            png_image image{};
            image.version = PNG_IMAGE_VERSION;
            image.width = 1920;
            image.height = 1080;
            image.format = PNG_FORMAT_GRAY;
            EXPECT_TRUE(png_image_write_to_file(&image, (std::string(prefix) + suffix).c_str(), 0,
                                                video.data(), 1920, nullptr));
            png_image_free(&image);
        }
    };
    const auto expect_guide = [&](const std::string &current, const std::string &next)
    {
        // The banner's lines, with the gaps between their parts closed up to one space.
        const auto single = [](std::string text)
        {
            text.erase(std::unique(text.begin(), text.end(),
                                   [](char a, char b) { return a == ' ' && b == ' '; }),
                       text.end());
            return text;
        };
        const auto controls = osd.controls();
        EXPECT_EQ(single(controls.line), current);
        EXPECT_EQ(single(controls.detail), next);
        // Drawn over the picture, along the bottom.
        EXPECT_GT(std::count_if(video.begin() + 800 * 1920, video.begin() + 1040 * 1920,
                                [](auto v) { return v != 100; }),
                  100000);
    };
    // The controls are painted on the control thread once a frame has asked for them.
    EXPECT_TRUE(osd.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 1));
    osd.input(-1, 1);
    ASSERT_TRUE(osd.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 1));
    expect_guide("Now " + ptv::locale::time_of_day(now - 1800) + " · Football & friends",
                 "Next " + ptv::locale::time_of_day(now + 1800) + " · Post-match <analysis>");
    capture("-banner.png");
    host::set_unix_time(now + 1800);
    osd.input(-1, 2);
    ASSERT_TRUE(osd.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 2));
    expect_guide("Now " + ptv::locale::time_of_day(now + 1800) + " · Post-match <analysis>", "");
    osd.input(IPTV_INPUT_CROSS, 3);
    std::fill(video.begin(), video.end(), 100);
    ASSERT_TRUE(osd.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 3));
    capture("-list.png");
    iptv_player_audio_state_t audio{};
    audio.count = 3;
    audio.selected_pid = 0x111;
    audio.tracks[0] = {0x111, 0x0f, "eng", 0};
    audio.tracks[1] = {0x112, 0x81, "spa", 0};
    audio.tracks[2] = {0x113, 0x87, "fra", 3};
    osd.set_audio_state(audio);
    EXPECT_EQ(osd.input(IPTV_INPUT_OPTIONS, 4), 1);
    std::fill(video.begin(), video.end(), 100);
    ASSERT_TRUE(osd.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 4));
    capture("-audio.png");
    iptv::SubtitleState subtitles;
    subtitles.tracks = {{11, iptv::SubtitleCodec::subrip, "eng", "English", false, false},
                        {12, iptv::SubtitleCodec::subrip, "spa", "Español", false, true}};
    subtitles.selected = 11;
    osd.set_subtitle_state(subtitles);
    EXPECT_EQ(osd.input(IPTV_INPUT_DOWN, 5), 1);  // Sound delay
    EXPECT_EQ(osd.input(IPTV_INPUT_DOWN, 5), 1);  // Subtitles
    EXPECT_EQ(osd.input(IPTV_INPUT_CROSS, 5), 1); // its list
    std::fill(video.begin(), video.end(), 100);
    ASSERT_TRUE(osd.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 5));
    capture("-subtitle-menu.png");
    EXPECT_EQ(osd.input(IPTV_INPUT_CIRCLE, 6), 1);
    EXPECT_EQ(osd.input(IPTV_INPUT_CIRCLE, 6), 1);
    auto cue = std::make_shared<iptv::SubtitleCue>();
    cue->text = "Hello, world!\n字幕测试";
    std::fill(video.begin(), video.end(), 100);
    ASSERT_TRUE(osd.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 10000000, {cue}));
    capture("-subtitles.png");
}

TEST_F(GuideTest, TimezonesGapsAndInvalidDates)
{
    EXPECT_EQ(ptv::xmltv_time("20261008173000 +0100"), now);
    EXPECT_EQ(ptv::xmltv_time("20261008123000 -0400"), now);
    EXPECT_EQ(ptv::xmltv_time("202610081630"), now);
    EXPECT_EQ(ptv::xmltv_time("20261008173000 BST"), now);
    EXPECT_EQ(ptv::xmltv_time("20260230123000 +0000"), 0);
    EXPECT_EQ(ptv::xmltv_time("20261008253000 +0000"), 0);
    EXPECT_EQ(ptv::xmltv_time("20261008163000 +0060"), 0);
    EXPECT_EQ(ptv::xmltv_time("invalid"), 0);
    ptv::Guide guide;
    parse(guide);
    ASSERT_EQ(guide.count(), 5u);
    ASSERT_NE(guide.now(catalog[0].id, now), nullptr);
    EXPECT_EQ(guide.now(catalog[0].id, now)->title, "Football & friends");
    EXPECT_EQ(guide.next(catalog[0].id, now)->title, "Post-match <analysis>");
    EXPECT_EQ(guide.now(catalog[0].id, now + 1800)->title, "Post-match <analysis>");
    EXPECT_EQ(guide.now(catalog[0].id, now + 5400), nullptr);
    EXPECT_EQ(guide.now(catalog[1].id, now)->title, "Headlines");
    EXPECT_EQ(guide.now(catalog[1].id, now + 3600), nullptr); // Unknown last stop is not guessed.
    EXPECT_TRUE(guide.matches_now(catalog[0].id, "football", now));
    EXPECT_FALSE(guide.matches_now(catalog[0].id, "previous", now));
}

TEST_F(GuideTest, GzipAndCacheRoundTripKeepTheLastGoodCopy)
{
    ptv::Guide guide;
    const std::string file = dir + "/guide.xml.gz";
    gzFile zip = gzopen(file.c_str(), "wb");
    ASSERT_NE(zip, nullptr);
    ASSERT_EQ(gzwrite(zip, kXml, sizeof(kXml) - 1), static_cast<int>(sizeof(kXml) - 1));
    ASSERT_EQ(gzclose(zip), Z_OK);
    std::ifstream input(file, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    ptv::XmltvReader reader(catalog, now, guide);
    for (std::size_t i = 0; i < bytes.size(); i += 3)
        ASSERT_TRUE(reader.feed(std::string_view(bytes).substr(i, 3)));
    ASSERT_TRUE(reader.finish());
    guide.saved_unix = static_cast<std::uint64_t>(now);
    ASSERT_TRUE(guide.save(dir + "/cache.db"));
    ptv::Guide loaded;
    ASSERT_TRUE(loaded.load(dir + "/cache.db", 42));
    EXPECT_EQ(loaded.count(), 5u);
    EXPECT_EQ(loaded.saved_unix, static_cast<std::uint64_t>(now));
    EXPECT_FALSE(loaded.load(dir + "/cache.db", 43));
    EXPECT_EQ(loaded.count(), 5u);
    ptv::Guide partial;
    ptv::XmltvReader truncated(catalog, now, partial);
    ASSERT_TRUE(truncated.feed(std::string_view(bytes).substr(0, bytes.size() - 4)));
    EXPECT_FALSE(truncated.finish());
    ptv::XmltvReader bad(catalog, now, partial);
    EXPECT_FALSE(bad.feed("<tv><programme></tv>"));
    ptv::XmltvReader wrong(catalog, now, partial);
    EXPECT_FALSE(wrong.feed("<html/>"));
    EXPECT_FALSE(wrong.finish());
}

// A read interrupted part way returns false and leaves the guide it had.
TEST_F(GuideTest, AnInterruptedReadKeepsTheGuideItHad)
{
    std::string xml = "<tv><channel id=\"news\"><display-name>News Two</display-name></channel>";
    for (int i = 0; i < 3000; ++i)
    {
        const auto at = static_cast<std::time_t>(now - 3600 + i * 60);
        char start[32]{}, stop[32]{};
        std::tm parts{};
        gmtime_r(&at, &parts);
        std::strftime(start, sizeof(start), "%Y%m%d%H%M%S +0000", &parts);
        const auto end = at + 60;
        gmtime_r(&end, &parts);
        std::strftime(stop, sizeof(stop), "%Y%m%d%H%M%S +0000", &parts);
        xml += std::string("<programme channel=\"news\" start=\"") + start + "\" stop=\"" + stop +
               "\"><title>Item</title></programme>";
    }
    ptv::Guide big;
    parse(big, xml + "</tv>");
    ASSERT_GT(big.count(), 1000u);
    ASSERT_TRUE(big.save(dir + "/cache.db"));
    ptv::Guide kept;
    parse(kept);
    const auto had = kept.count();
    struct Count
    {
        int calls = 0;
    } count;
    iptv::StoreControl control;
    control.context = &count;
    control.cancelled = [](void *context) { return ++static_cast<Count *>(context)->calls > 3; };
    EXPECT_FALSE(kept.load(dir + "/cache.db", 42, &control));
    EXPECT_GT(count.calls, 3); // stopped part way through the rows
    EXPECT_EQ(kept.count(), had);
    EXPECT_TRUE(kept.load(dir + "/cache.db", 42));
    EXPECT_EQ(kept.count(), big.count());
}

TEST_F(GuideTest, PlaylistAndXtreamMetadataSurviveCatalogStorage)
{
    ASSERT_EQ(catalog.guide_urls.size(), 1u);
    ASSERT_EQ(catalog[0].catchup, "default");
    EXPECT_EQ(catalog[0].catchup_days, "7");
    ASSERT_EQ(iptv::SaveCatalog(dir + "/channels.db", catalog), iptv::StoreStatus::ok);
    iptv::Catalog loaded;
    ASSERT_EQ(iptv::LoadCatalog(dir + "/channels.db", &loaded), iptv::StoreStatus::ok);
    EXPECT_EQ(loaded.guide_urls, catalog.guide_urls);
    EXPECT_EQ(loaded[0].catchup_source, catalog[0].catchup_source);
    const iptv::XtreamCredentials account{"https://service.invalid/sub", "user@home", "p&ss"};
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
    EXPECT_EQ(url, "https://service.invalid/sub/xmltv.php?username=user%40home&password=p%26ss");
    ASSERT_EQ(
        iptv::ParseXtreamLiveStreams(
            "[{\"stream_id\":123,\"name\":\"Sports\",\"tv_archive\":1,\"tv_archive_duration\":7}]",
            account, {}, 43, &loaded),
        iptv::XtreamStatus::ok);
    EXPECT_EQ(loaded[0].catchup, "xc");
    EXPECT_EQ(loaded[0].catchup_days, "7");
    const ptv::Programme old{now - 5400, now - 1800, "Previous", {}, {}};
    EXPECT_EQ(
        ptv::catchup_url(loaded[0], old, now),
        "https://service.invalid/sub/timeshift/user%40home/p%26ss/60/2026-10-08:15-00/123.ts");
    EXPECT_EQ(
        ptv::catchup_url(loaded[0], old, now, 60),
        "https://service.invalid/sub/timeshift/user%40home/p%26ss/60/2026-10-08:16-00/123.ts");
}

TEST_F(GuideTest, CatchupIsLimitedToTheAdvertisedArchive)
{
    const ptv::Programme old{now - 5400, now - 1800, "Previous", {}, {}};
    EXPECT_EQ(ptv::catchup_url(catalog[0], old, now),
              "https://archive.invalid/stream?start=" + std::to_string(old.start) +
                  "&end=" + std::to_string(old.end));
    EXPECT_TRUE(ptv::catchup_url(catalog[0], old, now + 8 * 86400).empty());
    EXPECT_TRUE(
        ptv::catchup_url(catalog[0], {now - 1800, now + 1800, "Live", {}, {}}, now).empty());
    auto channel = catalog[0].Copy();
    channel.catchup = "append";
    channel.catchup_source = "?start={Y}{m}{d}{H}{M}{S}&duration={duration}";
    EXPECT_EQ(ptv::catchup_url(channel, old, now),
              "https://live.invalid/one.m3u8?start=20261008150000&duration=3600");
    channel.catchup_source = "?start={unsupported}";
    EXPECT_TRUE(ptv::catchup_url(channel, old, now).empty());
}

TEST_F(GuideTest, DownloadSearchPlaybackAndFailedRefreshWorkTogether)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    ASSERT_EQ(model.guide().count(), 5u);
    model.set_query("football");
    ASSERT_EQ(model.visible_count(), 1u);
    const auto index = model.visible(0);
    const auto entries = model.guide().programmes(model.channel(index).id);
    ASSERT_EQ(entries.size(), 3u);
    ASSERT_TRUE(model.play_programme(index, entries[0]));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_FALSE(request.reconnect_live);
    EXPECT_FALSE(request.live);
    EXPECT_FALSE(request.record_channel_result);
    EXPECT_NE(request.urls[0].find("archive.invalid"), request.urls[0].npos);
    EXPECT_FALSE(model.play_programme(index, entries[2]));
    ASSERT_TRUE(model.play_programme(index, entries[1]));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_TRUE(request.record_channel_result);
    EXPECT_TRUE(request.live);
    EXPECT_EQ(request.urls[0], model.channel(index).url);
    host::set_network(false, "");
    model.refresh_guide();
    settle(model);
    EXPECT_EQ(model.guide().count(), 5u);
    EXPECT_NE(model.guide_status().find("failed"), model.guide_status().npos);
    model.close();
    ptv::Model offline(dir);
    ASSERT_TRUE(offline.open());
    settle(offline);
    EXPECT_EQ(offline.guide().count(), 5u);
    offline.close();
}

// A failed guide of one source is not said of another's saved guide.
TEST_F(GuideTest, SwitchingBackShowsTheSavedGuidesStatus)
{
    const auto good = dir + "/good.m3u", bad = dir + "/bad.m3u", xml = dir + "/guide.xml";
    std::ofstream(good) << kPlaylist;
    std::ofstream(bad) << "#EXTM3U x-tvg-url=\"https://broken.invalid/guide.xml\"\n"
                          "#EXTINF:-1,Other\nhttps://live.invalid/other.ts\n";
    std::ofstream(xml) << kXml;
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource a{3,  1,  "Good", "https://lists.invalid/good.m3u",
                           {}, {}, {},     ptv::RefreshSchedule::manual};
        ptv::SavedSource b{5,  1,  "Bad", "https://lists.invalid/bad.m3u",
                           {}, {}, {},    ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&a));
        ASSERT_TRUE(library.save_source(&b));
        ASSERT_TRUE(library.select_source(3));
    }
    host::set_network(true, "");
    host::set_network_response("https://lists.invalid/good.m3u", good);
    host::set_network_response("https://lists.invalid/bad.m3u", bad);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    host::set_network_response("https://broken.invalid/guide.xml", bad); // not XMLTV
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    ASSERT_EQ(model.guide().count(), 5u);
    const auto ready = model.guide_status();
    EXPECT_EQ(ready, ptv::status_text(ptv::ModelStatus::guide_up_to_date));
    model.use_saved_source(5);
    settle(model);
    ASSERT_EQ(model.selected_source_id(), 5);
    EXPECT_EQ(model.guide_status(), ptv::status_text(ptv::ModelStatus::guide_failed));
    model.use_saved_source(3);
    settle(model);
    EXPECT_EQ(model.guide().count(), 5u);
    EXPECT_EQ(model.guide_status(), ready);
    model.close();
}

// A saved guide older than its refresh interval is not called up to date.
TEST_F(GuideTest, AStaleSavedGuideIsShownAsSaved)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    host::set_unix_time(static_cast<std::uint64_t>(now - 2 * 86400)); // saved two days ago
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        settle(model);
        ASSERT_EQ(model.guide().count(), 5u);
        EXPECT_EQ(model.guide_status(), ptv::status_text(ptv::ModelStatus::guide_up_to_date));
        model.close();
    }
    host::set_network(false, "");
    {
        ptv::Model fresh(dir);
        ASSERT_TRUE(fresh.open());
        settle(fresh); // read on a job
        EXPECT_EQ(fresh.guide_status(), ptv::status_text(ptv::ModelStatus::guide_up_to_date));
        fresh.close();
    }
    host::set_unix_time(static_cast<std::uint64_t>(now));
    const auto download = host::hold({"iptv-guide", "start"}); // it would fail
    ptv::Model stale(dir);
    ASSERT_TRUE(stale.open());
    read_saved(stale);
    EXPECT_EQ(stale.guide().count(), 5u);
    EXPECT_EQ(stale.guide_status(), ptv::status_text(ptv::ModelStatus::guide_saved));
    host::release(download);
    stale.close();
}

// A source with no saved guide says nothing of it until a download does.
TEST_F(GuideTest, NoSavedGuideHasNoStatusUntilADownload)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        settle(model);
        ASSERT_EQ(model.guide().count(), 5u);
        model.close();
    }
    int removed = 0;
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        if (entry.path().filename().string().find("guide") != std::string::npos &&
            entry.path().extension() != ".xml")
            removed += std::filesystem::remove(entry.path()) ? 1 : 0;
    ASSERT_GT(removed, 0);
    const auto list = host::hold({"iptv-catalog", "start"}); // the network stays the list's
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.refresh();
    for (int i = 0; i < 600 && model.reading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(model.reading());
    EXPECT_TRUE(model.refreshing());
    EXPECT_EQ(model.guide().count(), 0u);
    EXPECT_EQ(model.guide_status(), "");
    host::release(list);
    model.close();
}

// Once a download has said how the guide stands, reading its file again says nothing new.
TEST_F(GuideTest, ARereadAfterADownloadKeepsTheDownloadsStatus)
{
    const iptv::XtreamCredentials account{"http://x.invalid", "viewer", "secret"};
    int number = 0;
    const auto answer = [&](const std::string &url, std::string_view body)
    {
        const auto path = dir + "/response" + std::to_string(number++);
        std::ofstream(path) << body;
        host::set_network_response(url, path);
    };
    const auto action = [&](std::string_view name)
    {
        std::string url;
        EXPECT_TRUE(iptv::BuildXtreamApiUrl(account, name, &url));
        return url;
    };
    std::string guide, canonical;
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &guide));
    ASSERT_TRUE(iptv::CanonicalizeStreamUrl(guide, &canonical));
    answer(action(""), R"({"user_info":{"auth":1,"status":"Active"}})");
    answer(action("get_live_categories"), R"([{"category_id":1,"category_name":"A"}])");
    answer(action("get_live_streams"), R"([{"stream_id":7,"name":"News Two","category_id":1}])");
    answer(canonical, kXml);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{3,  2,       "Account", account.server_url, account.username,
                                account.password, {}, ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(3));
    }
    host::set_network(true, "");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open()); // no saved guide yet
    settle(model);
    ASSERT_GT(model.guide().count(), 0u);
    const auto downloaded = model.guide_status();
    ASSERT_EQ(downloaded, ptv::status_text(ptv::ModelStatus::guide_up_to_date));
    host::set_unix_time(static_cast<std::uint64_t>(now + 2 * 86400)); // the file is stale now
    model.vod().select(ptv::VodKind::movies); // holds back the guide download that follows
    ASSERT_TRUE(model.vod().busy() || model.vod().requested());
    ASSERT_TRUE(model.set_guide_url(model.selected_source_id(), "")); // re-reads the file
    EXPECT_FALSE(model.guide_refreshing());
    read_saved(model); // on a job
    EXPECT_FALSE(model.guide_refreshing());
    EXPECT_GT(model.guide().count(), 0u);
    EXPECT_EQ(model.guide_status(), downloaded);
    model.close();
}

TEST_F(GuideTest, CustomGuideOverridesKeepSourceHeadersOnTheirOrigin)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    host::set_network_response("https://source.invalid/guide.xml", xml);
    host::set_network_response("https://foreign.invalid/guide.xml", xml);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{
            2,  1,  "Protected source",          "https://source.invalid/list.m3u", {},
            {}, {}, ptv::RefreshSchedule::manual};
        source.extra_headers = "X-Provider-Key: fixture-secret";
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(source.id));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    ASSERT_EQ(model.guide().count(), 5u);
    const auto initial = host::requests();
    ASSERT_FALSE(initial.empty());
    EXPECT_EQ(initial.back().url, "https://guide.invalid/guide.xml.gz");
    EXPECT_TRUE(initial.back().extra_headers.empty());

    ASSERT_TRUE(model.set_guide_url(2, "https://source.invalid/guide.xml"));
    settle(model);
    EXPECT_EQ(host::requests().back().extra_headers, "X-Provider-Key: fixture-secret");
    ASSERT_TRUE(model.set_guide_url(2, "https://foreign.invalid/guide.xml"));
    settle(model);
    const auto foreign = host::requests().back();
    EXPECT_EQ(foreign.url, "https://foreign.invalid/guide.xml");
    EXPECT_TRUE(foreign.extra_headers.empty());
    EXPECT_EQ(model.guide().count(), 5u);
    model.close();
}

TEST_F(GuideTest, ExplicitMatchesOverrideAutomaticNamesAndAllowSharedGuideIds)
{
    const std::string first(catalog[0].id), second(catalog[1].id);
    ptv::Guide guide;
    const std::map<std::string, std::string> mapping{
        {first, "news"}, {second, "news"}, {"missing-channel", "station"}};
    ptv::XmltvReader reader(catalog, now, guide, mapping);
    ASSERT_TRUE(reader.feed(kXml));
    ASSERT_TRUE(reader.finish());
    ASSERT_EQ(guide.programmes(first).size(), 2u);
    ASSERT_EQ(guide.programmes(second).size(), 2u);
    EXPECT_EQ(guide.programmes(first)[0].title, "Headlines");
    EXPECT_TRUE(guide.programmes("missing-channel").empty());
    ptv::Guide shared_auto;
    ptv::XmltvReader shared(catalog, now, shared_auto, {{first, "news"}});
    ASSERT_TRUE(shared.feed(kXml));
    ASSERT_TRUE(shared.finish());
    EXPECT_EQ(shared_auto.programmes(first).size(), 2u);
    EXPECT_EQ(shared_auto.programmes(second).size(), 2u);
    ptv::Guide unknown;
    ptv::XmltvReader no_match(catalog, now, unknown, {{second, "does-not-exist"}});
    ASSERT_TRUE(no_match.feed(kXml));
    ASSERT_TRUE(no_match.finish());
    EXPECT_TRUE(unknown.programmes(second).empty());
    EXPECT_EQ(unknown.programmes(first).size(), 3u);
}
TEST_F(GuideTest, GuideConfigurationPersistsIsolatesSourcesAndClearsOnIdentityChange)
{
    ptv::Library library;
    const auto database = dir + "/library.sqlite3";
    ASSERT_TRUE(library.open(database));
    ptv::SavedSource a{0,  1,  "A", "https://one.invalid/list",
                       {}, {}, {},  ptv::RefreshSchedule::manual};
    ptv::SavedSource b{0,  1,  "B", "https://two.invalid/list",
                       {}, {}, {},  ptv::RefreshSchedule::manual};
    ASSERT_TRUE(library.save_source(&a));
    ASSERT_TRUE(library.save_source(&b));
    EXPECT_FALSE(library.set_guide_url(a.id, "file:///etc/passwd"));
    ASSERT_TRUE(library.set_guide_url(a.id, "https://guide.invalid/custom.xml"));
    ASSERT_TRUE(library.set_guide_mapping(a.id, "channel", "news"));
    ASSERT_TRUE(library.set_guide_mapping(a.id, "channel", "station"));
    EXPECT_TRUE(library.guide_url(b.id).empty());
    EXPECT_TRUE(library.guide_mapping(b.id).empty());
    EXPECT_FALSE(library.set_guide_mapping(a.id, "channel", "bad\nvalue"));
    library.close();
    ASSERT_TRUE(library.open(database));
    EXPECT_EQ(library.guide_url(a.id), "https://guide.invalid/custom.xml");
    EXPECT_EQ(library.guide_mapping(a.id).at("channel"), "station");
    a.name = "Renamed";
    ASSERT_TRUE(library.save_source(&a));
    EXPECT_FALSE(library.guide_mapping(a.id).empty());
    a.url = "https://replacement.invalid/list";
    ASSERT_TRUE(library.save_source(&a));
    EXPECT_TRUE(library.guide_url(a.id).empty());
    EXPECT_TRUE(library.guide_mapping(a.id).empty());
}
TEST_F(GuideTest, OverrideAndMatchingInvalidateOldGuideAndSurviveOfflineRestart)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    host::set_network_response("https://guide.invalid/custom.xml", xml);
    std::string first;
    {
        ptv::Model model(dir);
        ptv::TextInput keys(model);
        ASSERT_TRUE(model.open());
        settle(model);
        first = model.channel(0).id;
        ASSERT_EQ(model.guide().programmes(first).size(), 3u);
        const hui::ui::Fonts fonts{};
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::SourcesScreen sources(shared);
        hui::ui::Feedback feedback;
        run_source_menu(sources, feedback, 3); // XMLTV guide
        test::typing_frame(keys, model);
        EXPECT_NE(host::keyboard_title().find("XMLTV URL"), std::string::npos);
        host::set_keyboard_text("https://guide.invalid/custom.xml");
        test::typing_frame(keys, model);
        settle(model);
        ptv::GuideSheet sheet(shared);
        sheet.open(first, feedback);
        hui::InputFrame input;
        input.pressed = hui::action_bit(hui::Action::menu);
        sheet.handle(input, feedback);
        input = {};
        input.nav = hui::Direction::down;
        for (int i = 0; i < 4; ++i)
            sheet.handle(input, feedback);
        input = {};
        input.pressed = hui::action_bit(hui::Action::confirm);
        sheet.handle(input, feedback);
        test::typing_frame(keys, model);
        EXPECT_NE(host::keyboard_title().find("XMLTV channel ID"), std::string::npos);
        host::set_keyboard_text("news");
        test::typing_frame(keys, model);
        settle(model);
        EXPECT_EQ(model.guide().programmes(first).size(), 2u);
        EXPECT_FALSE(model.set_guide_mapping("unknown-channel", "news"));
        ASSERT_TRUE(model.hide_category("US / Sports / Football", true));
        EXPECT_FALSE(model.set_guide_mapping(first, "station"));
        EXPECT_LT(model.position_of(first), 0);
        ASSERT_TRUE(model.hide_category("US / Sports / Football", false));
        model.close();
    }
    host::set_network(false, "");
    ptv::Model offline(dir);
    ASSERT_TRUE(offline.open());
    settle(offline);
    EXPECT_EQ(offline.guide_match(first), "news");
    EXPECT_EQ(offline.guide().programmes(first).size(), 2u);
    ASSERT_TRUE(offline.set_guide_mapping(first, "does-not-exist"));
    settle(offline);
    EXPECT_TRUE(offline.guide().programmes(first).empty());
    // Clearing the override restores the provider URL; automatic matching is separately restored.
    ASSERT_TRUE(offline.set_guide_url(offline.selected_source_id(), ""));
    settle(offline);
    ASSERT_TRUE(offline.set_guide_mapping(first, ""));
    settle(offline);
    host::set_network(true, playlist);
    offline.refresh_guide();
    settle(offline);
    EXPECT_EQ(offline.guide().programmes(first).size(), 3u);
    offline.close();
}

TEST_F(GuideTest, TimingCorrectionIsAbsoluteAndCachesKeepOriginalUtc)
{
    ptv::Guide guide;
    parse(guide);
    const auto id = catalog[0].id;
    const auto original = guide.programmes(id)[0].start;
    ASSERT_TRUE(guide.set_time_shift(60));
    EXPECT_EQ(guide.programmes(id)[0].start, original + 3600);
    ASSERT_TRUE(guide.set_time_shift(60));
    EXPECT_EQ(guide.programmes(id)[0].start, original + 3600);
    ASSERT_TRUE(guide.set_time_shift(-30));
    EXPECT_EQ(guide.programmes(id)[0].start, original - 1800);
    EXPECT_FALSE(guide.set_time_shift(721));
    EXPECT_EQ(guide.programmes(id)[0].start, original - 1800);
    ASSERT_TRUE(guide.save(dir + "/timing-guide.db"));
    ptv::Guide loaded;
    ASSERT_TRUE(loaded.load(dir + "/timing-guide.db", 42));
    EXPECT_EQ(loaded.programmes(id)[0].start, original);
    ASSERT_TRUE(loaded.set_time_shift(-30));
    EXPECT_EQ(loaded.programmes(id)[0].start, original - 1800);
    ASSERT_TRUE(loaded.set_time_shift(0));
    EXPECT_EQ(loaded.programmes(id)[0].start, original);
    ptv::Guide invalid;
    invalid.channels["bad"] = {{INT64_MAX - 100, INT64_MAX - 10, "Overflow", {}, {}}};
    EXPECT_FALSE(invalid.set_time_shift(30));
    EXPECT_EQ(invalid.channels["bad"][0].start, INT64_MAX - 100);
}

TEST_F(GuideTest, CatchupCorrectionChangesOnlyRequestedArchiveTime)
{
    const ptv::Programme old{now - 5400, now - 1800, "Previous", {}, {}};
    EXPECT_EQ(ptv::catchup_url(catalog[0], old, now, 30),
              "https://archive.invalid/stream?start=" + std::to_string(old.start + 1800) +
                  "&end=" + std::to_string(old.end + 1800));
    EXPECT_EQ(ptv::catchup_url(catalog[0], old, now, -60),
              "https://archive.invalid/stream?start=" + std::to_string(old.start - 3600) +
                  "&end=" + std::to_string(old.end - 3600));
    EXPECT_TRUE(
        ptv::catchup_url(catalog[0], {now, now + 3600, "Future", {}, {}}, now, -720).empty());
    EXPECT_TRUE(ptv::catchup_url(catalog[0], old, now, 1441).empty());
    EXPECT_EQ(old.start, now - 5400);
}

TEST_F(GuideTest, TimingPersistsPerSourceAndResetsForChangedProvider)
{
    ptv::Library library;
    const auto path = dir + "/timing-library.db";
    ASSERT_TRUE(library.open(path));
    ptv::SavedSource one{10, 1, "One", "https://one.invalid/list", {}, {}, {}};
    ptv::SavedSource two{11, 1, "Two", "https://two.invalid/list", {}, {}, {}};
    ASSERT_TRUE(library.save_source(&one));
    ASSERT_TRUE(library.save_source(&two));
    ASSERT_TRUE(library.set_guide_timing(one.id, 60, -30));
    EXPECT_FALSE(library.set_guide_timing(one.id, 721, 0));
    EXPECT_FALSE(library.set_guide_timing(99, 30, 30));
    ASSERT_TRUE(library.close());
    ASSERT_TRUE(library.open(path));
    EXPECT_EQ(library.guide_timing(one.id), (std::pair{60, -30}));
    EXPECT_EQ(library.guide_timing(two.id), (std::pair{0, 0}));
    one.name = "Renamed";
    ASSERT_TRUE(library.save_source(&one));
    EXPECT_EQ(library.guide_timing(one.id), (std::pair{60, -30}));
    one.url = "https://replacement.invalid/list";
    ASSERT_TRUE(library.save_source(&one));
    EXPECT_EQ(library.guide_timing(one.id), (std::pair{0, 0}));
    ASSERT_TRUE(library.set_guide_timing(two.id, -30, 90));
    ASSERT_TRUE(library.remove_source(two.id));
    EXPECT_EQ(library.guide_timing(two.id), (std::pair{0, 0}));
}

TEST_F(GuideTest, ControllerTimingUpdatesGuideHomeSearchAndSurvivesOfflineRestart)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    std::string id;
    std::int64_t original = 0;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        settle(model);
        const auto source = model.selected_source_id();
        id = model.channel(0).id;
        original = model.guide().programmes(id)[0].start;
        const hui::ui::Fonts fonts{};
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::SourcesScreen screen(shared);
        hui::ui::Feedback feedback;
        run_source_menu(screen, feedback, 2); // Guide timing
        ASSERT_TRUE(screen.choosing_timing());
        hui::InputFrame input;
        input.nav = hui::Direction::right;
        screen.handle(input, feedback);
        EXPECT_EQ(model.guide_timing(source), (std::pair{30, 0}));
        EXPECT_EQ(model.guide().programmes(id)[0].start, original + 1800);
        model.report_watch(id);
        ASSERT_FALSE(model.home_items()[2].empty());
        EXPECT_EQ(model.home_items()[2][0].detail, "Football & friends");
        const auto rows = model.search_results("Previous match");
        ASSERT_EQ(rows.size(), 1u);
        EXPECT_EQ(rows[0].programme_start, original + 1800);
        const auto shifted = model.guide().programmes(id)[0];
        const auto original_url = ptv::catchup_url(
            model.channel(0), {original, original + 3600, "Previous", {}, {}}, now);
        EXPECT_EQ(model.programme_url(model.channel(0), shifted, now), original_url);
        input.nav = hui::Direction::down;
        screen.handle(input, feedback);
        input.nav = hui::Direction::left;
        screen.handle(input, feedback);
        EXPECT_EQ(model.guide_timing(source), (std::pair{30, -30}));
        EXPECT_EQ(model.programme_url(model.channel(0), shifted, now),
                  "https://archive.invalid/stream?start=" + std::to_string(original - 1800) +
                      "&end=" + std::to_string(original + 1800));
        input = {};
        input.pressed = hui::action_bit(hui::Action::confirm);
        screen.handle(input, feedback);
        EXPECT_EQ(model.guide_timing(source), (std::pair{30, 0}));
        input.pressed = hui::action_bit(hui::Action::back);
        screen.handle(input, feedback);
        EXPECT_FALSE(screen.choosing_timing());
        model.refresh_guide();
        settle(model);
        EXPECT_EQ(model.guide().programmes(id)[0].start, original + 1800);
        model.close();
    }
    host::set_network(false, "");
    ptv::Model offline(dir);
    ASSERT_TRUE(offline.open());
    settle(offline);
    EXPECT_EQ(offline.guide().programmes(id)[0].start, original + 1800);
    EXPECT_EQ(offline.guide_timing(offline.selected_source_id()), (std::pair{30, 0}));
    offline.close();
}

TEST_F(GuideTest, LockedProfileCannotChangeGuideTiming)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    ptv::Parental parental;
    ASSERT_TRUE(parental.load(dir + "/prosperotv-parental-v1.txt"));
    ASSERT_TRUE(parental.set_pin("836295"));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    EXPECT_FALSE(model.set_guide_timing(model.selected_source_id(), 60, 0));
    EXPECT_EQ(model.guide_timing(model.selected_source_id()), (std::pair{0, 0}));
    model.close();
}

TEST_F(GuideTest, SavedSourceSearchAppliesInactiveProvidersOwnTiming)
{
    const auto playlist = dir + "/list.m3u", xml = dir + "/guide.xml";
    std::ofstream(playlist) << kPlaylist;
    std::ofstream(xml) << kXml;
    host::set_network(true, playlist);
    host::add_playlist_source(dir);
    host::set_network_response("https://guide.invalid/guide.xml.gz", xml);
    const std::string url = "https://second.invalid/list.m3u";
    const auto fingerprint = iptv::CustomSourceId(url);
    const auto cached = iptv::ParseExtendedM3u(
        "#EXTM3U\n#EXTINF:-1,Second channel\nhttps://second.invalid/live.ts\n", fingerprint);
    ASSERT_EQ(cached.size(), 1u);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-10.sqlite3", cached),
              iptv::StoreStatus::ok);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{10, 1,  "Second provider",           url, {},
                                {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.set_guide_timing(source.id, -60, 30));
    }
    ptv::Guide guide;
    guide.source_id = fingerprint;
    guide.channels[std::string(cached[0].id)] = {{now - 3600, now, "Second programme", {}, {}}};
    ASSERT_TRUE(guide.save(dir + "/prosperotv-source-10.sqlite3.guide.sqlite3"));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    settle(model);
    const auto active = model.selected_source_id();
    ASSERT_TRUE(model.set_guide_timing(active, 30, 0));
    model.begin_search();
    model.set_query("Second programme");
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading());
    const auto results = model.search_results("Second programme");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].saved_source_id, 10);
    EXPECT_EQ(results[0].programme_start, now - 7200);
    EXPECT_EQ(model.selected_source_id(), active);
    ASSERT_TRUE(model.activate_search_result(results[0]));
    EXPECT_EQ(model.selected_source_id(), 10);
    settle(model); // its guide is read on a job
    ASSERT_EQ(model.guide().programmes(cached[0].id).size(), 1u);
    EXPECT_EQ(model.guide().programmes(cached[0].id)[0].start, now - 7200);
    model.close();
}
} // namespace
