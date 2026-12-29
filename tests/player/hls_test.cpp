// ProsperoTV - HLS films and channels through the whole player.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_test.h"

#include <cstdio>

namespace player_test
{
namespace
{

class HlsTest : public PlayerTest
{
  protected:
    static std::string Segment(const std::string &name, unsigned number)
    {
        char text[32];
        std::snprintf(text, sizeof(text), "-%02u.ts", number);
        return name + text;
    }
    void ServeFile(const std::string &name)
    {
        Reply reply;
        reply.body = Fixture("hls/" + name);
        server.on("/hls/" + name, reply);
    }
    // A film of ten two-second segments, in two qualities.
    std::string ServeFilm()
    {
        ServeFile("master.m3u8");
        for (const std::string quality : {"high", "low"})
        {
            ServeFile(quality + ".m3u8");
            for (unsigned i = 0; i < 10; ++i)
                ServeFile(Segment(quality, i));
        }
        return server.url("/hls/master.m3u8");
    }
    // A channel of two-second segments: its playlist names the latest five and moves with the
    // time. With `last`, it ends after that segment.
    std::string ServeChannel(unsigned last = 44)
    {
        for (unsigned i = 0; i <= last; ++i)
            ServeFile(Segment("live", i));
        const auto on_air = std::make_shared<std::uint64_t>(0);
        server.on("/hls/live.m3u8",
                  [on_air, last](const Request &request)
                  {
                      if (!*on_air)
                          *on_air = request.at_us;
                      const auto newest = std::min<unsigned>(
                          last, 4 + static_cast<unsigned>((request.at_us - *on_air) / 2000000u));
                      std::string list = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
                                         "#EXT-X-MEDIA-SEQUENCE:" +
                                         std::to_string(newest - 4) + "\n";
                      for (unsigned i = newest - 4; i <= newest; ++i)
                          list += "#EXTINF:2.0,\n" + Segment("live", i) + "\n";
                      if (last < 44 && newest == last)
                          list += "#EXT-X-ENDLIST\n";
                      Reply reply;
                      reply.body = std::make_shared<const std::string>(list);
                      return reply;
                  });
        return server.url("/hls/live.m3u8");
    }
    static Options Watching()
    {
        Options options;
        options.live = options.reconnect = true;
        return options;
    }
};

// ---- films ----

TEST_F(HlsTest, PlaysAFilmToItsEndInItsBestQuality)
{
    Play(ServeFilm());
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    EXPECT_EQ(units.size(), 500u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(units.front().width, 320u);
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_TRUE(server.Requests("/hls/low-05.ts").empty());
}

TEST_F(HlsTest, PlaysTheQualityTheViewerChose)
{
    const auto url = ServeFilm();
    Play(url);
    ASSERT_TRUE(WaitForPictures(25)) << iptv_player_last_error();
    iptv_player_quality_state_t state{};
    iptv_player_quality_state(&state);
    EXPECT_EQ(Stop(), 1);
    ASSERT_EQ(state.count, 2u);
    EXPECT_EQ(state.variants[state.selected].height, 180u);

    const auto &low = state.variants[state.selected == 0 ? 1 : 0];
    EXPECT_EQ(low.height, 90u);
    iptv_player_set_quality(&low);
    console::Reset();
    Play(url);
    ASSERT_TRUE(WaitForPictures(25)) << iptv_player_last_error();
    iptv_player_quality_state(&state);
    EXPECT_EQ(Stop(), 1);
    EXPECT_EQ(state.variants[state.selected].height, 90u);
    for (const auto &unit : console::Units())
        ASSERT_EQ(unit.width, 160u);
    EXPECT_FALSE(server.Requests("/hls/low-00.ts").empty());
}

TEST_F(HlsTest, FallsBackWhenTheBestQualityIsMissing)
{
    // A failure here with no picture and result 1, about once in several hundred runs, is a defect
    // of the player and not of the test: while it restarts, StopRequested() (src/iptv_player.cpp)
    // can take the stop that StopReadAhead() gives the old decoder for the viewer's.
    const auto url = ServeFilm();
    Reply missing;
    missing.status = 404;
    server.on("/hls/high.m3u8", missing);
    Play(url);
    ASSERT_TRUE(WaitForPictures(25)) << iptv_player_last_error();
    EXPECT_EQ(Stop(), 1);
    EXPECT_EQ(console::Units().back().width, 160u);
}

TEST_F(HlsTest, SeeksInAFilm)
{
    Play(ServeFilm());
    ASSERT_TRUE(WaitForPosition(kSecond)) << iptv_player_last_error();
    const auto landed = FirstAfter([] { EXPECT_EQ(Seek(14 * kSecond), 0); });
    ASSERT_TRUE(landed);
    EXPECT_NEAR(static_cast<double>(landed->pts_us), static_cast<double>(kFileStart) + 14e6, 1.1e6);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_NEAR(static_cast<double>(console::Pictures().back().pts_us),
                static_cast<double>(kFileStart) + 19.96e6, 0.1e6);
}

TEST_F(HlsTest, ResumesASegmentThatBroke)
{
    const auto url = ServeFilm();
    const auto body = Fixture("hls/high-04.ts");
    server.on("/hls/high-04.ts",
              [body](const Request &request)
              {
                  Reply reply;
                  reply.body = body;
                  reply.burst = 20000;
                  reply.bytes_per_second = 400000;
                  if (request.offset < 50000)
                      reply.drop_at = 50000;
                  return reply;
              });
    Play(url);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), 500u);
    EXPECT_TRUE(Unbroken(console::Units()));
    ASSERT_EQ(server.Requests("/hls/high-04.ts").size(), 2u);
    EXPECT_EQ(server.Requests("/hls/high-04.ts")[1].offset, 50000);
}

TEST_F(HlsTest, SaysWhyAPlaylistWasRefused)
{
    Play(server.url("/hls/none.m3u8"));
    EXPECT_LT(Wait(), 0);
    EXPECT_STREQ(iptv_player_last_error(),
                 "Playlist request failed: stream is offline or no longer exists (HTTP 404).");
}

// ---- channels ----

TEST_F(HlsTest, SendsTheRightHeadersOnMasterPlaylistsRefreshesAndSegments)
{
    for (bool live : {true, false})
    {
        const auto url = live ? ServeChannel(6) : ServeFilm();
        auto options = live ? Watching() : Options{};
        options.playlist_headers = {url, "Authorization: manifest", "Authorization: segment"};
        Play(url, options);
        EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    }
    EXPECT_GT(server.Requests("/hls/live.m3u8").size(), 1u);
    EXPECT_FALSE(server.Requests("/hls/master.m3u8").empty());
    EXPECT_FALSE(server.Requests("/hls/high.m3u8").empty());
    EXPECT_FALSE(server.Requests("/hls/high-00.ts").empty());
    EXPECT_FALSE(server.Requests("/hls/live-02.ts").empty());
    for (const auto &request : server.Requests())
        EXPECT_EQ(request.authorization, request.path.ends_with(".m3u8") ? "manifest" : "segment")
            << request.path;
}

TEST_F(HlsTest, PlaysAChannelAcrossItsPlaylists)
{
    Play(ServeChannel(), Watching());
    // It starts three segments from the end of a list of five: these pictures take more lists.
    ASSERT_TRUE(WaitForPictures(400)) << iptv_player_last_error();
    EXPECT_EQ(Stop(), 1);
    EXPECT_STREQ(iptv_player_last_error(), "");
    EXPECT_TRUE(Unbroken(console::Units()));
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_GE(server.Requests("/hls/live.m3u8").size(), 5u);
    EXPECT_TRUE(server.Requests("/hls/live-01.ts").empty());
    EXPECT_EQ(server.Requests("/hls/live-02.ts").size(), 1u);
}

TEST_F(HlsTest, AChannelThatEndsPlaysToItsLastPicture)
{
    Play(ServeChannel(6), Watching());
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), 250u); // segments 2 to 6
    EXPECT_TRUE(Unbroken(console::Units()));
}

TEST_F(HlsTest, SkipsASegmentThatIsGone)
{
    const auto url = ServeChannel(8);
    Reply gone;
    gone.status = 404;
    server.on("/hls/live-05.ts", gone);
    Play(url, Watching());
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    // Segments 6 to 8 whole, after a jump. What was still unplayed of segment 4 is lost there:
    // see DISABLED_PlaysWhatCameBeforeADiscontinuity.
    std::vector<console::Unit> before, after;
    for (const auto &unit : console::Units())
        (unit.run == console::Units().back().run ? after : before).push_back(unit);
    EXPECT_EQ(after.size(), 150u);
    EXPECT_TRUE(Unbroken(after));
    EXPECT_TRUE(Unbroken(before));
    EXPECT_GT(before.size(), 75u);
    EXPECT_EQ(server.Requests("/hls/live-05.ts").size(), 3u);
}

TEST_F(HlsTest, SaysThatAChannelStoppedMoving)
{
    const auto url = ServeChannel();
    Reply frozen;
    frozen.body = std::make_shared<const std::string>(
        "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:0\n#EXTINF:2.0,\nlive-00.ts\n"
        "#EXTINF:2.0,\nlive-01.ts\n#EXTINF:2.0,\nlive-02.ts\n");
    server.on("/hls/live.m3u8", frozen);
    Play(url, Watching());
    EXPECT_LT(Wait(), 0);
    EXPECT_STREQ(iptv_player_last_error(), "The live channel stopped producing video.");
    EXPECT_GE(console::Units().size(), 149u); // the last waits for a next one
}

// Timeshift::discontinuity() (src/iptv_timeshift.cpp) empties the buffer that live playback
// reads from, played or not, and the decoder's queue goes with it. So at a new timeline (an
// advertisement, a reconnect) everything that was downloaded and not yet shown is skipped.
// Timeshift::packet() does the same where the timestamps jump. A fix also has to change
// tests/test_iptv_timeshift.cpp, which expects today's behaviour at a provider's boundary.
TEST_F(HlsTest, DISABLED_PlaysWhatCameBeforeADiscontinuity)
{
    const auto url = ServeChannel();
    std::string list = "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:0\n";
    for (unsigned i = 0; i < 6; ++i)
        list += std::string(i == 3 ? "#EXT-X-DISCONTINUITY\n" : "") + "#EXTINF:2.0,\n" +
                Segment("live", i) + "\n";
    Reply reply;
    reply.body = std::make_shared<const std::string>(list + "#EXT-X-ENDLIST\n");
    server.on("/hls/live.m3u8", reply);
    Play(url, Watching());
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), 300u);
    EXPECT_GE(console::Pictures().size(), 290u);
}

TEST_F(HlsTest, LeavesAChannelPromptly)
{
    Play(ServeChannel(), Watching());
    ASSERT_TRUE(WaitForPictures(50)) << iptv_player_last_error();
    const auto asked = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - asked, kPromptly);
}

} // namespace
} // namespace player_test
