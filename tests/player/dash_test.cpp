// ProsperoTV - DASH timing, transport and direct sample playback.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include "iptv_dash_history.h"
#include "player_test.h"

#include <filesystem>

namespace player_test
{
namespace
{
using namespace iptv::dash;
constexpr auto base = "https://example.invalid/live/index.mpd?signature=one";

TEST(DashReader, RecognizesUrl)
{
    EXPECT_TRUE(IsManifestUrl(base));
    EXPECT_FALSE(IsManifestUrl("https://example.invalid/live?path=index.mpd"));
}

class DashPlayback : public PlayerTest
{
  protected:
    void serve(const std::string &path, const std::string &body)
    {
        Reply reply;
        reply.body = std::make_shared<const std::string>(body);
        server.on(path, reply);
    }

    void media(const std::string &folder = "dash")
    {
        for (const auto &entry :
             std::filesystem::directory_iterator("build/player-tests/fixtures/" + folder))
        {
            if (entry.path().extension() != ".m4s")
                continue;
            const auto name = entry.path().filename().string();
            serve("/" + name, *Fixture(folder + "/" + name));
        }
    }
};

class DashSelection : public DashPlayback
{
  protected:
    std::string ladder(bool throttle = false)
    {
        media("dash-ladder");
        auto xml = *Fixture("dash-ladder/index.mpd");
        const auto english = xml.find("lang=\"eng\"");
        xml.insert(xml.find("<Representation", english),
                   R"(<Label>English</Label><Role value="main"/>)");
        const auto spanish = xml.find("lang=\"spa\"");
        xml.insert(xml.find("<Representation", spanish), R"(<Label>Spanish</Label>)");
        serve("/choices.mpd", xml);
        if (throttle)
        {
            for (int i = 1; i <= 20; ++i)
            {
                const auto path = std::string("/chunk-stream0-") + (i < 10 ? "0000" : "000") +
                                  std::to_string(i) + ".m4s";
                Reply slow;
                slow.body = Fixture("dash-ladder" + path);
                slow.bytes_per_second = 42000;
                server.on(path, slow);
            }
        }
        return server.url("/choices.mpd");
    }

    static iptv_player_quality_state_t Quality()
    {
        iptv_player_quality_state_t state{};
        iptv_player_quality_state(&state);
        return state;
    }

    bool choose(unsigned pid)
    {
        if (iptv_player_select_audio(pid) != IPTV_STREAM_OK)
            return false;
        return Until([&] { return !Audio().pending || !Running(); }, 5) && Running();
    }
};

TEST_F(DashSelection, ManualQualityReopensAtThePresentedPosition)
{
    const auto url = ladder();
    Play(url);
    ASSERT_TRUE(WaitForPictures(62));
    const auto state = Quality();
    ASSERT_EQ(state.count, 2u);
    ASSERT_LT(state.selected, state.count);
    EXPECT_EQ(state.variants[state.selected].width, 320u);
    const auto low = state.variants[1 - state.selected];
    EXPECT_EQ(low.width, 160u);
    EXPECT_LT(low.bandwidth, state.variants[state.selected].bandwidth);
    EXPECT_EQ(Stop(), 1);
    const auto position = Media().position_us;
    EXPECT_GT(position, 2 * kSecond);
    EXPECT_EQ(Media().duration_us, 20 * kSecond);
    console::Reset();
    iptv_player_set_quality(&low);
    Options options;
    options.start_us = position;
    Play(url, options);
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    const auto chosen = Quality();
    ASSERT_LT(chosen.selected, chosen.count);
    EXPECT_EQ(chosen.variants[chosen.selected].bandwidth, low.bandwidth);
    EXPECT_EQ(console::Pictures().front().pts_us, position);
    EXPECT_TRUE(server.Requests("/chunk-stream1-00001.m4s").empty());
    for (const auto &unit : console::Units())
        EXPECT_EQ(unit.width, 160u);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashSelection, SwitchLanguageMuteAndRestoreRetainEveryVideoSample)
{
    const auto url = ladder();
    Play(url);
    ASSERT_TRUE(WaitForPictures(22));
    const auto audio = Audio();
    ASSERT_EQ(audio.count, 2u);
    EXPECT_STREQ(audio.languages[0], "eng");
    EXPECT_STREQ(audio.languages[1], "spa");
    EXPECT_STREQ(audio.titles[1], "Spanish");
    const auto english = audio.tracks[0].pid;
    const auto spanish = audio.tracks[1].pid;
    EXPECT_EQ(audio.selected_pid, english);
    EXPECT_TRUE(server.Requests("/init-stream3.m4s").empty());
    ASSERT_TRUE(choose(spanish));
    EXPECT_EQ(Audio().result, IPTV_STREAM_OK);
    EXPECT_EQ(Audio().selected_pid, spanish);
    ASSERT_TRUE(WaitForPictures(25));
    ASSERT_FALSE(console::Sounds().empty());
    EXPECT_EQ(console::Sounds().back().channels, 2u);
    ASSERT_TRUE(choose(0));
    EXPECT_TRUE(Audio().disabled);
    EXPECT_EQ(Audio().selected_pid, 0u);
    ASSERT_TRUE(WaitForPictures(6));
    const auto muted = console::Sounds().size();
    ASSERT_TRUE(WaitForPictures(15));
    EXPECT_EQ(console::Sounds().size(), muted);
    ASSERT_TRUE(choose(english));
    EXPECT_EQ(Audio().selected_pid, english);
    ASSERT_TRUE(WaitForPictures(25));
    EXPECT_GT(console::Sounds().size(), muted);
    EXPECT_EQ(console::Sounds().back().channels, 1u);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    ASSERT_EQ(units.size(), 500u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(units.front().decoder, units.back().decoder);
    EXPECT_EQ(server.Requests("/init-stream0.m4s").size(), 1u);
    for (int i = 1; i <= 20; ++i)
        EXPECT_EQ(server
                      .Requests(std::string("/chunk-stream0-") + (i < 10 ? "0000" : "000") +
                                std::to_string(i) + ".m4s")
                      .size(),
                  1u);
}

TEST_F(DashSelection, InvalidOrMissingAudioKeepsThePreviousTrack)
{
    const auto url = ladder();
    Reply unavailable;
    unavailable.status = 404;
    server.on("/init-stream3.m4s", unavailable);
    Play(url);
    ASSERT_TRUE(WaitForPictures(15));
    const auto audio = Audio();
    ASSERT_EQ(audio.count, 2u);
    ASSERT_TRUE(choose(9999));
    EXPECT_EQ(Audio().result, IPTV_STREAM_INVALID_ARGUMENT);
    ASSERT_TRUE(choose(audio.tracks[1].pid));
    EXPECT_LT(Audio().result, 0);
    EXPECT_EQ(Audio().selected_pid, audio.selected_pid);
    EXPECT_FALSE(Audio().disabled);
    ASSERT_TRUE(WaitForPictures(30));
    EXPECT_EQ(console::Sounds().back().channels, 1u);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashSelection, SelectedLanguageSurvivesChangedIdsInAlreadyBufferedPeriods)
{
    media("dash-ladder");
    const auto xml = *Fixture("dash-ladder/index.mpd");
    const auto start = xml.find("<AdaptationSet");
    const auto body = xml.substr(start, xml.find("</Period>") - start);
    auto next = body;
    const auto id = next.find("id=\"2\" contentType=\"audio\"");
    ASSERT_NE(id, std::string::npos);
    next.replace(id, 6, "id=\"42\"");
    serve("/periods.mpd", "<MPD><Period duration=\"PT6S\">" + body +
                              "</Period><Period start=\"PT6S\" duration=\"PT6S\">" + next +
                              "</Period></MPD>");
    Play(server.url("/periods.mpd"));
    ASSERT_TRUE(WaitForPictures(20)) << iptv_player_last_error();
    ASSERT_EQ(Audio().count, 2u);
    ASSERT_TRUE(choose(Audio().tracks[1].pid));
    ASSERT_TRUE(WaitForPictures(165));
    EXPECT_EQ(Audio().selected_pid, Audio().tracks[1].pid);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto sounds = console::Sounds();
    ASSERT_GT(sounds.size(), 525u);
    EXPECT_EQ(sounds.back().channels, 2u);
    const auto units = console::Units();
    ASSERT_EQ(units.size(), 300u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(units.front().decoder, units.back().decoder);
}

TEST_F(DashSelection, MissingBestRepresentationFallsBackBeforeOpeningDecoder)
{
    const auto url = ladder();
    Reply unavailable;
    unavailable.status = 404;
    server.on("/init-stream0.m4s", unavailable);
    Play(url);
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    const auto q = Quality();
    ASSERT_LT(q.selected, q.count);
    EXPECT_EQ(q.variants[q.selected].width, 160u);
    EXPECT_EQ(console::Units().front().width, 160u);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashSelection, AutomaticReductionNeedsSlowDownloadsAndStarvation)
{
    const auto url = ladder(true);
    iptv_player_set_auto_quality(1);
    Play(url);
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    const auto q = Quality();
    ASSERT_EQ(q.count, 2u);
    EXPECT_EQ(q.automatic, 1u);
    EXPECT_EQ(Wait(), 1) << iptv_player_last_error();
    iptv_hls_quality_t reduction{};
    ASSERT_TRUE(iptv_player_take_auto_quality(&reduction));
    EXPECT_EQ(reduction.width, 160u);
    const auto position = Media().position_us;
    EXPECT_GT(position, 5 * kSecond);
    console::Reset();
    iptv_player_set_quality(&reduction);
    iptv_player_set_auto_quality(1);
    Options options;
    options.start_us = position;
    Play(url, options);
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    EXPECT_EQ(console::Units().front().width, 160u);
    EXPECT_EQ(Stop(), 1);
    EXPECT_FALSE(iptv_player_take_auto_quality(&reduction));
}

TEST_F(DashSelection, LostVideoSegmentFallsBackAtTheMatchingPresentationBoundary)
{
    const auto url = ladder();
    Reply unavailable;
    unavailable.status = 404;
    server.on("/chunk-stream0-00006.m4s", unavailable);
    Play(url);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    ASSERT_EQ(units.size(), 500u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(units[0].width, 320u);
    EXPECT_EQ(units[125].width, 160u);
    EXPECT_EQ(units[125].pts_us, 5 * kSecond);
    EXPECT_EQ(server.Requests("/chunk-stream0-00006.m4s").size(), 3u);
    EXPECT_TRUE(server.Requests("/chunk-stream1-00005.m4s").empty());
    EXPECT_EQ(server.Requests("/chunk-stream1-00006.m4s").size(), 1u);
}

TEST_F(DashSelection, HealthyAutomaticPlaybackKeepsTheBestRendition)
{
    const auto url = ladder();
    iptv_player_set_auto_quality(1);
    Play(url);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    iptv_hls_quality_t unused{};
    EXPECT_FALSE(iptv_player_take_auto_quality(&unused));
    EXPECT_TRUE(server.Requests("/init-stream1.m4s").empty());
    EXPECT_EQ(console::Units().size(), 500u);
}

TEST_F(DashSelection, LiveAudioSwitchSurvivesRepeatedRefreshes)
{
    ladder();
    auto xml = *Fixture("dash-ladder/index.mpd");
    const auto type = xml.find("type=\"static\"");
    ASSERT_NE(type, std::string::npos);
    xml.replace(
        type, 13,
        R"(type="dynamic" minimumUpdatePeriod="PT0.25S" suggestedPresentationDelay="PT7S")");
    serve("/live.mpd", xml);
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    ASSERT_EQ(Audio().count, 2u);
    const auto spanish = Audio().tracks[1].pid;
    ASSERT_TRUE(choose(spanish));
    ASSERT_TRUE(WaitForPictures(55));
    EXPECT_EQ(Audio().selected_pid, spanish);
    ASSERT_FALSE(console::Sounds().empty());
    EXPECT_EQ(console::Sounds().back().channels, 2u);
    EXPECT_GE(server.Requests("/live.mpd").size(), 2u);
    EXPECT_EQ(Stop(), 1);
    EXPECT_TRUE(Unbroken(console::Units()));
}

TEST_F(DashSelection, DashTimeshiftFollowsAudioSelectionDuringReplay)
{
    const auto url = ladder();
    Options options;
    options.live = true;
    Play(url, options);
    ASSERT_TRUE(WaitForPictures(125));
    ASSERT_EQ(Audio().count, 2u);
    const auto spanish = Audio().tracks[1].pid;
    ASSERT_TRUE(choose(spanish));
    ASSERT_TRUE(WaitForPictures(35));
    ASSERT_TRUE(FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); }));
    ASSERT_TRUE(WaitForPictures(75));
    EXPECT_EQ(Audio().selected_pid, spanish);
    ASSERT_FALSE(console::Sounds().empty());
    EXPECT_EQ(console::Sounds().back().channels, 2u);
    ASSERT_TRUE(choose(0));
    ASSERT_TRUE(WaitForPictures(40));
    EXPECT_TRUE(Audio().disabled);
    ASSERT_TRUE(FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); }));
    ASSERT_TRUE(WaitForPictures(55));
    EXPECT_TRUE(Audio().disabled);
    EXPECT_EQ(server.Requests("/chunk-stream0-00001.m4s").size(), 1u);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashPlayback, DirectSamplesWithReorderedVideoAndUnequalAudioBoundaries)
{
    media();
    serve("/index.mpd?x=1", *Fixture("dash/index.mpd"));
    const auto url = server.url("/index.mpd?x=1");
    Options options;
    options.authorization = "test-channel";
    Play(url, options);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    for (const auto &request : server.Requests())
        EXPECT_EQ(request.authorization, "test-channel");
    EXPECT_GE(console::Units().size(), 150u);
    EXPECT_GT(console::Sounds().size(), 260u);
    EXPECT_GT(console::PictureCount(), 100u);
    EXPECT_EQ(server.Requests("/init-stream0.m4s").size(), 1u);
    EXPECT_EQ(server.Requests("/init-stream1.m4s").size(), 1u);
}

TEST_F(DashPlayback, ExtensionlessManifestIsNotFetchedTwice)
{
    media();
    serve("/live", *Fixture("dash/index.mpd"));
    Options options;
    options.live = true;
    Play(server.url("/live"), options);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests("/live").size(), 1u);
    EXPECT_GT(console::PictureCount(), 0u);
}

// Use the same segment clock in both Periods. The second starts at 3 s in
// presentation time. One refresh announces its video before its audio.
std::string PeriodXml(int id, bool audio)
{
    const auto manifest = *Fixture("dash/index.mpd");
    const auto first = manifest.find("<AdaptationSet");
    const auto second = manifest.find("<AdaptationSet", first + 1);
    return "<Period id=\"" + std::to_string(id) + "\" duration=\"PT3S\">" +
           manifest.substr(first, (audio ? manifest.find("</Period>") : second) - first) +
           "</Period>";
}

TEST(DashTimeshift, WrapAndExpiryKeepOnlyCompleteAccessPoints)
{
    History history(13, 30);
    ASSERT_TRUE(history.available());
    const auto append = [&](Time time, bool key)
    {
        Batch batch;
        batch.start_us = time;
        batch.end_us = time + 10;
        batch.period_us = time < 20 ? 0 : 20;
        batch.format.coded_width = time < 20 ? 160 : 320;
        batch.samples.push_back({time, time, 5, {1, 2, 3}, true, false});
        batch.samples.push_back({time + 4, time + 4, 6, {4}, false, true});
        batch.samples.push_back({time + 5, time + 5, 5, {5, 6}, true, key});
        batch.bytes = 6;
        history.append(batch);
    };
    append(0, true);
    append(10, false);
    append(20, true);
    Batch copy;
    EXPECT_FALSE(history.read(1, copy));
    EXPECT_EQ(history.window().first, 25);
    const auto key = history.seek(0);
    ASSERT_TRUE(key);
    ASSERT_TRUE(history.read(key->sequence, copy, &*key));
    EXPECT_EQ(copy.period_us, 20);
    EXPECT_EQ(copy.format.coded_width, 320u);
    ASSERT_EQ(copy.samples.size(), 2u);
    EXPECT_FALSE(copy.samples.front().video);
    EXPECT_EQ(copy.samples.back().data, (std::vector<std::uint8_t>{5, 6}));
    EXPECT_TRUE(copy.samples.back().independent);
    EXPECT_EQ(copy.bytes, 3u);
    append(30, false);
    append(40, false);
    EXPECT_FALSE(history.seek(0));
    EXPECT_FALSE(history.read(key->sequence, copy));
    append(50, true);
    append(0, true);
    EXPECT_EQ(history.window().first, 5);
    EXPECT_EQ(history.window().end, 10);
    EXPECT_EQ(history.oldest(), history.next() - 1);
}

TEST(DashTimeshift, TimeLimitAndGoLiveReserve)
{
    History history(4096, 5 * second);
    for (Time i = 0; i < 10; ++i)
    {
        Batch batch;
        batch.start_us = i * second;
        batch.end_us = batch.start_us + second;
        batch.samples.push_back({batch.start_us, batch.start_us, second, {1}, true, true});
        batch.bytes = 1;
        history.append(batch);
    }
    EXPECT_EQ(history.window().first, 5 * second);
    ASSERT_TRUE(history.seek(0));
    EXPECT_EQ(history.seek(0)->pts, 5 * second);
    EXPECT_EQ(history.seek(10 * second)->pts, 7 * second);
    EXPECT_EQ(history.seek(8500000)->pts, 8 * second);
}

TEST_F(DashSelection, DashTimeshiftMutedReaderStillFollowsNewPeriods)
{
    media();
    const auto initial =
        R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)" + PeriodXml(0, true);
    serve("/live.mpd", initial + "</MPD>");
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    ASSERT_TRUE(WaitForPictures(8));
    ASSERT_EQ(iptv_player_select_audio(0), IPTV_STREAM_OK);
    // The first short Period can already be in the decoder. Publish the
    // next one so the player has samples on which to apply the request.
    const auto next = initial + PeriodXml(1, true);
    serve("/live.mpd", next + "</MPD>");
    ASSERT_TRUE(Until([] { return !Audio().pending; }, 3));
    ASSERT_TRUE(Audio().disabled);
    serve("/live.mpd", next + PeriodXml(2, true) + PeriodXml(3, true) + "</MPD>");
    ASSERT_TRUE(Until([] { return Live().last_us >= 11900000; }, 4)) << Live().last_us;
    ASSERT_TRUE(FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); }));
    ASSERT_TRUE(WaitForPictures(30));
    EXPECT_TRUE(Audio().disabled);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashPlayback, DashTimeshiftKeepsFollowingLiveAcrossPeriodsWhilePaused)
{
    media();
    std::string xml = R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)";
    const auto initial = xml + PeriodXml(0, true) + "</MPD>";
    for (int i = 0; i < 10; ++i)
        xml += PeriodXml(i, true);
    xml += "</MPD>";
    auto extend = std::make_shared<std::atomic<bool>>(false);
    server.on("/live.mpd",
              [initial, xml, extend](const Request &)
              {
                  Reply reply;
                  reply.body = std::make_shared<const std::string>(*extend ? xml : initial);
                  return reply;
              });
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    ASSERT_TRUE(WaitForPictures(8)) << iptv_player_last_error();
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_live(1), 0); }));
    ASSERT_TRUE(Until([] { return Live().paused; }, 3));
    Pass(kSecond);
    const auto paused = console::Pictures();
    *extend = true;
    ASSERT_TRUE(Until([] { return Live().last_us >= 29900000; }, 6)) << Live().last_us;
    EXPECT_EQ(console::PictureCount(), paused.size());
    EXPECT_FALSE(Live().expired);
    const auto downloads = server.Requests("/chunk-stream0-00001.m4s").size();
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_live(0), 0); }));
    ASSERT_TRUE(WaitForPictures(110));
    EXPECT_LE(console::Pictures()[paused.size()].pts_us, paused.back().pts_us + 120000);
    const auto back = FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); });
    ASSERT_TRUE(back);
    EXPECT_LT(back->pts_us, 200000u);
    ASSERT_TRUE(WaitForPictures(35));
    const auto forward = FirstAfter(
        []
        {
            EXPECT_EQ(iptv_player_seek_live(4), 0);
            EXPECT_EQ(iptv_player_seek_live(5), 0);
        });
    ASSERT_TRUE(forward);
    EXPECT_NEAR(static_cast<double>(forward->pts_us), 10e6, 1e6);
    ASSERT_TRUE(WaitForPictures(20));
    const auto live = FirstAfter([] { EXPECT_EQ(iptv_player_go_live(), 0); });
    ASSERT_TRUE(live);
    EXPECT_GE(live->pts_us, 26 * kSecond);
    EXPECT_LE(live->pts_us, 28 * kSecond);
    ASSERT_TRUE(WaitForPictures(20));
    EXPECT_EQ(server.Requests("/chunk-stream0-00001.m4s").size(), downloads);
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_live(1), 0); }));
    ASSERT_TRUE(Until([] { return Live().paused; }, 3));
    EXPECT_EQ(Stop(), 1);
    EXPECT_FALSE(Live().available);
}

TEST_F(DashPlayback, DashTimeshiftResumesAtOldestKeyWhenThePausedPositionExpires)
{
    media();
    const auto live = R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)" + PeriodXml(0, true);
    serve("/live.mpd", live + "</MPD>");
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    ASSERT_TRUE(WaitForPictures(8));
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_live(1), 0); }));
    ASSERT_TRUE(Until([] { return Live().paused; }, 3));
    // Advance publication without having to wait five real minutes.
    auto extended = live;
    for (int i = 1; i < 102; ++i)
        extended += PeriodXml(i, true);
    serve("/live.mpd", extended + "</MPD>");
    ASSERT_TRUE(Until([] { return Live().last_us >= 305900000 || !Live().paused; }, 12))
        << Live().last_us << " " << iptv_player_last_error();
    const auto state = Live();
    ASSERT_TRUE(state.paused);
    ASSERT_TRUE(state.expired);
    EXPECT_GE(state.first_us, 6 * kSecond);
    EXPECT_LT(state.position_us, state.first_us);
    const auto resume = FirstAfter([] { EXPECT_EQ(iptv_player_pause_live(0), 0); });
    ASSERT_TRUE(resume);
    EXPECT_NEAR(static_cast<double>(resume->pts_us), static_cast<double>(state.first_us), 120000);
    ASSERT_TRUE(WaitForPictures(15));
    ASSERT_TRUE(FirstAfter([] { EXPECT_EQ(iptv_player_go_live(), 0); }));
    EXPECT_FALSE(Live().expired);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashPlayback, ShortRefreshFailureAndIncompleteSuccessorKeepBothClocks)
{
    media();
    const auto head = PeriodXml(0, true);
    const auto live = R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)" + head;
    const auto final = "<MPD>" + head + PeriodXml(1, true) + "</MPD>";
    server.on("/index.mpd",
              [&](const Request &request)
              {
                  Reply r;
                  const auto revision = request.count == 1   ? live + "</MPD>"
                                        : request.count == 2 ? "<MPD>"
                                        : request.count == 3 ? live + PeriodXml(1, false) + "</MPD>"
                                                             : final;
                  r.body = std::make_shared<const std::string>(revision);
                  return r;
              });
    Options options;
    options.live = true;
    Play(server.url("/index.mpd"), options);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests("/index.mpd").size(), 4u);
    EXPECT_EQ(server.Requests("/chunk-stream0-00001.m4s").size(), 2u);
    EXPECT_EQ(server.Requests("/chunk-stream1-00001.m4s").size(), 2u);
    const auto units = console::Units();
    ASSERT_EQ(units.size(), 150u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(units.front().decoder, units.back().decoder);
    EXPECT_GT(console::Sounds().size(), 260u);
}

TEST_F(DashPlayback, LivePicturesStartWhileTheManifestIsUnchanged)
{
    media();
    serve("/live.mpd",
          R"(<MPD type="dynamic" minimumUpdatePeriod="PT1S">)" + PeriodXml(0, true) + "</MPD>");
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    EXPECT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    EXPECT_TRUE(Running());
    Stop();
    EXPECT_EQ(server.Requests("/chunk-stream0-00001.m4s").size(), 1u);
    EXPECT_EQ(server.Requests("/init-stream1.m4s").size(), 1u);
}

TEST_F(DashPlayback, RetainsOutgoingAudioWhenAnAdIsAdvertisedEarly)
{
    media();
    const auto head = PeriodXml(0, true);
    auto late = head;
    const auto audio = late.find("contentType=\"audio\"");
    const auto timeline = late.find("<SegmentTimeline>", audio);
    const auto end = late.find("</SegmentTimeline>", timeline);
    ASSERT_NE(end, std::string::npos);
    // Only the first audio fragment has arrived. A later MPD completes
    // this Period and supplies the audio for the newly announced one.
    late.replace(timeline, end - timeline, R"(<SegmentTimeline><S t="0" d="45056"/>)");
    const auto early = R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)" + late +
                       PeriodXml(1, false) + "</MPD>";
    const auto complete = "<MPD>" + head + PeriodXml(1, true) + "</MPD>";
    server.on("/break.mpd",
              [early, complete](const Request &request)
              {
                  Reply reply;
                  reply.body =
                      std::make_shared<const std::string>(request.count == 1 ? early : complete);
                  return reply;
              });
    Play(server.url("/break.mpd"));
    ASSERT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    ASSERT_EQ(units.size(), 150u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(server.Requests("/chunk-stream1-00002.m4s").size(), 2u);
    EXPECT_EQ(server.Requests("/chunk-stream0-00001.m4s").size(), 2u);
}

TEST_F(DashPlayback, SixSecondBurstsBuildReserveWhileTheDecoderIsBusy)
{
    media("dash-long");
    auto xml = *Fixture("dash-long/index.mpd");
    const auto type = xml.find("type=\"static\"");
    ASSERT_NE(type, std::string::npos);
    xml.replace(type, 13,
                R"(type="dynamic" minimumUpdatePeriod="PT6S" suggestedPresentationDelay="PT4S")");
    serve("/live.mpd", xml);
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    ASSERT_TRUE(WaitForPictures(20)) << iptv_player_last_error();
    // Joining at 12 s would leave less than a full publication interval and
    // margin. Both fragments must already be available while 6 s is playing.
    EXPECT_EQ(console::Pictures().front().pts_us, 6 * kSecond);
    EXPECT_TRUE(server.Requests("/chunk-stream0-00001.m4s").empty());
    EXPECT_EQ(server.Requests("/chunk-stream0-00002.m4s").size(), 1u);
    EXPECT_EQ(server.Requests("/chunk-stream0-00003.m4s").size(), 1u);
    EXPECT_EQ(server.Requests("/chunk-stream1-00003.m4s").size(), 1u);
    ASSERT_TRUE(WaitForPictures(145));
    Stop();
    EXPECT_GT(console::Sounds().size(), 260u);
    EXPECT_TRUE(Unbroken(console::Units()));
}

TEST_F(DashPlayback, ReadsOnlyTheRequestedByteRanges)
{
    std::string file;
    const auto append = [&](const std::string &name)
    {
        const auto begin = file.size();
        file += *Fixture("dash/" + name + ".m4s");
        return std::to_string(begin) + "-" + std::to_string(file.size() - 1);
    };
    std::string list = "<Initialization range=\"" + append("init-stream0") + "\"/>";
    for (int i = 1; i <= 3; ++i)
        list +=
            "<SegmentURL mediaRange=\"" + append("chunk-stream0-0000" + std::to_string(i)) + "\"/>";
    serve("/single.mp4", file);
    serve("/list.mpd", R"(<MPD><Period duration="PT3S"><AdaptationSet contentType="video">
          <Representation id="0" frameRate="25"><BaseURL>single.mp4</BaseURL>
          <SegmentList duration="1">)" +
                           list + "</SegmentList></Representation></AdaptationSet></Period></MPD>");
    Play(server.url("/list.mpd"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), 75u);
    const auto ranges = server.Requests("/single.mp4");
    ASSERT_EQ(ranges.size(), 4u);
    std::int64_t at = 0;
    for (const auto &request : ranges)
    {
        EXPECT_EQ(request.offset, at);
        EXPECT_GE(request.end, at);
        at = request.end + 1;
    }
    EXPECT_EQ(at, static_cast<std::int64_t>(file.size()));
}

TEST_F(DashPlayback, SingleFileIndexAndSegmentsUseTheMediaOrigin)
{
    // Three one-second subsegments after a version-1 SIDX.
    const auto init = Fixture("dash/init-stream0.m4s");
    std::string index, media;
    const auto word = [&](std::uint32_t value)
    {
        for (int shift = 24; shift >= 0; shift -= 8)
            index.push_back(static_cast<char>(value >> shift));
    };
    for (auto value : {76u, 0x73696478u, 0x01000000u, 1u, 1000u, 0u, 0u, 0u, 0u, 3u})
        word(value);
    for (int i = 1; i <= 3; ++i)
    {
        const auto bytes = Fixture("dash/chunk-stream0-0000" + std::to_string(i) + ".m4s");
        word(bytes->size());
        word(1000);
        word(0x90000000);
        media += *bytes;
    }
    StreamServer cdn;
    Reply reply;
    reply.body = std::make_shared<const std::string>(*init + index + media);
    cdn.on("/file.mp4", reply);
    serve("/index.mpd", R"(<MPD><Period duration="PT3S"><AdaptationSet contentType="video">
        <Representation id="0" frameRate="25"><BaseURL>)" +
                            cdn.url("/file.mp4") + "</BaseURL><SegmentBase indexRange=\"" +
                            std::to_string(init->size()) + "-" +
                            std::to_string(init->size() + index.size() - 1) +
                            "\"><Initialization range=\"0-" + std::to_string(init->size() - 1) +
                            "\"/></SegmentBase></Representation></AdaptationSet></Period></MPD>");
    const auto url = server.url("/index.mpd");
    Options options;
    options.authorization = "test-channel";
    Play(url, options);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), 75u);
    const auto requests = cdn.Requests();
    ASSERT_EQ(requests.size(), 5u);
    EXPECT_EQ(requests[0].offset, static_cast<Time>(init->size()));
    EXPECT_EQ(requests[1].offset, 0);
    for (const auto &request : requests)
        EXPECT_TRUE(request.authorization.empty());
}

TEST_F(DashPlayback, UnsupportedProtectedManifestDoesNotStartMediaRequests)
{
    auto xml = PeriodXml(0, false);
    xml.insert(xml.find("<Representation"), "<ContentProtection schemeIdUri=\"urn:example\"/>");
    serve("/protected.mpd", "<MPD>" + xml + "</MPD>");
    Play(server.url("/protected.mpd"));
    EXPECT_LT(Wait(), 0);
    EXPECT_TRUE(console::Units().empty());
    EXPECT_EQ(server.Requests().size(), 1u);
}

TEST_F(DashPlayback, LeavingDuringManifestReadCancelsTheWorker)
{
    Reply stalled;
    stalled.silent = true;
    server.on("/wait.mpd", stalled);
    Play(server.url("/wait.mpd"));
    ASSERT_TRUE(Until([&] { return !server.Requests().empty(); }));
    const auto at = console::Now();
    Stop();
    EXPECT_LT(console::Now() - at, kPromptly);
}
} // namespace
} // namespace player_test
