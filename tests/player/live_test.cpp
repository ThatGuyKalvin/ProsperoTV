// ProsperoTV - Live channels through the whole player: plain streams, breaks, pause and rewind.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_test.h"

namespace player_test
{
namespace
{

class LiveTest : public PlayerTest
{
  protected:
    static constexpr double kBytesPerSecond = 55400; // live.ts, ninety seconds

    // A channel is on air whether or not anybody watches: every connection gets it from where
    // it is now, a few seconds at once and then at its own pace.
    static Handler Channel()
    {
        const auto on_air = std::make_shared<std::uint64_t>(0);
        const auto recording = Fixture("live.ts");
        return [on_air, recording](const Request &request)
        {
            if (!*on_air)
                *on_air = request.at_us;
            const auto seconds = static_cast<double>(request.at_us - *on_air) / 1000000.0;
            const auto packets = static_cast<std::size_t>(seconds * kBytesPerSecond / 188.0);
            Reply reply;
            reply.body = std::make_shared<const std::string>(
                recording->substr(std::min(packets * 188u, recording->size())));
            reply.sized = reply.ranges = false;
            reply.burst = static_cast<std::int64_t>(kBytesPerSecond * 5.0);
            reply.bytes_per_second = kBytesPerSecond;
            return reply;
        };
    }
    static Options Watching()
    {
        Options options;
        options.live = options.reconnect = true;
        return options;
    }
    static std::vector<console::Unit> UnitsLike(const console::Picture &picture)
    {
        std::vector<console::Unit> found;
        for (const auto &unit : console::Units())
            if (unit.decoder == picture.decoder && unit.run == picture.run)
                found.push_back(unit);
        return found;
    }
};

TEST_F(LiveTest, PlaysUntilTheViewerLeaves)
{
    server.on("/live/1.ts", Channel());
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(250)) << iptv_player_last_error();
    const auto asked = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - asked, kPromptly);
    EXPECT_STREQ(iptv_player_last_error(), "");
    EXPECT_TRUE(Unbroken(console::Units()));
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_EQ(server.Requests().size(), 1u);
    EXPECT_GT(console::Sounds().size(), 400u);
}

TEST_F(LiveTest, ReconnectsAfterABreak)
{
    server.on("/live/1.ts", Channel());
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(50)) << iptv_player_last_error();
    for (unsigned breaks = 1; breaks <= 2; ++breaks)
    {
        const auto after = FirstAfter([this] { server.DropConnections(); });
        ASSERT_TRUE(after) << iptv_player_last_error();
        EXPECT_EQ(server.Requests().size(), breaks + 1);
        ASSERT_TRUE(WaitForPictures(50));
        EXPECT_TRUE(Unbroken(UnitsLike(*after)));
    }
    EXPECT_EQ(Stop(), 1);
    EXPECT_STREQ(iptv_player_last_error(), "");
}

TEST_F(LiveTest, ReconnectsWhenTheStreamEnds)
{
    const auto channel = Channel();
    server.on("/live/1.ts",
              [channel](const Request &request)
              {
                  auto reply = channel(request);
                  if (request.count == 1)
                      reply.drop_at = 400000;
                  return reply;
              });
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForSecondTimeline()) << iptv_player_last_error();
    EXPECT_EQ(server.Requests().size(), 2u);
    ASSERT_TRUE(WaitForPictures(50));
    EXPECT_EQ(Stop(), 1);
}

TEST_F(LiveTest, ReconnectsAfterASilence)
{
    const auto channel = Channel();
    server.on("/live/1.ts",
              [channel](const Request &request)
              {
                  auto reply = channel(request);
                  if (request.count == 1)
                      reply.stall_at = 400000;
                  return reply;
              });
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForSecondTimeline()) << iptv_player_last_error();
    ASSERT_TRUE(WaitForPictures(50));
    EXPECT_EQ(Stop(), 1);
}

TEST_F(LiveTest, LeavesPromptlyWhileTheChannelIsSilent)
{
    auto reply = Channel()({});
    reply.stall_at = 400000;
    server.on("/live/1.ts", reply);
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(50)) << iptv_player_last_error();
    ASSERT_TRUE(Until([] { return console::Now() > console::LastPicture().at_us + kSecond; }));
    const auto asked = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - asked, kPromptly);
}

TEST_F(LiveTest, GivesUpWhenTheProviderIsGone)
{
    server.on("/live/1.ts", Channel());
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(50)) << iptv_player_last_error();
    server.Refuse();
    EXPECT_LT(Wait(), 0);
    EXPECT_TRUE(std::string(iptv_player_last_error()).starts_with("Channel request failed: "))
        << iptv_player_last_error();
}

TEST_F(LiveTest, MovesToTheNextAddressWhenTheFirstGoesAway)
{
    StreamServer second;
    server.on("/live/1.ts", Channel());
    second.on("/live/1.ts", Channel());
    const std::string first_address = server.origin(), second_address = second.origin();
    const char *addresses[] = {first_address.c_str(), second_address.c_str()};
    iptv_player_set_origin_aliases(addresses, 2);
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(50)) << iptv_player_last_error();
    EXPECT_TRUE(second.Requests().empty());
    ASSERT_TRUE(FirstAfter([this] { server.Refuse(); })) << iptv_player_last_error();
    ASSERT_TRUE(WaitForPictures(50));
    EXPECT_EQ(Stop(), 1);
    char moved[256] = {};
    EXPECT_NE(iptv_player_hop_url(moved, sizeof(moved)), 0u);
    EXPECT_EQ(std::string(moved), second.url("/live/1.ts"));
}

TEST_F(LiveTest, SaysWhyTheProviderRefused)
{
    Reply reply;
    reply.status = 403;
    server.on("/live/1.ts", reply);
    Play(server.url("/live/1.ts"), Watching());
    EXPECT_LT(Wait(), 0);
    EXPECT_STREQ(iptv_player_last_error(),
                 "Channel request failed: access denied by the channel provider (HTTP 403).");
}

TEST_F(LiveTest, SaysThatAPageIsNoChannel)
{
    Reply reply;
    reply.body = std::make_shared<const std::string>("<html>" + std::string(5000, ' ') +
                                                     "Your subscription has ended.</html>");
    server.on("/live/1.ts", reply);
    Play(server.url("/live/1.ts"), Watching());
    EXPECT_LT(Wait(), 0);
    EXPECT_STREQ(iptv_player_last_error(),
                 "The channel did not provide a valid MPEG-TS stream (packet sync failed).");
}

TEST_F(LiveTest, PausesAndGoesOnFromThere)
{
    server.on("/live/1.ts", Channel());
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(75)) << iptv_player_last_error();
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_live(1), 0); }));
    ASSERT_TRUE(Until([] { return Live().paused != 0; }));
    Pass(kSecond); // pictures already on their way
    const auto paused_at = console::Pictures();
    Pass(6 * kSecond);
    EXPECT_EQ(console::PictureCount(), paused_at.size());
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_live(0), 0); }));
    ASSERT_TRUE(WaitForPictures(75));
    EXPECT_EQ(Stop(), 1);
    // Nothing of the channel is lost, however long the pause was.
    EXPECT_LE(console::Pictures()[paused_at.size()].pts_us, paused_at.back().pts_us + 3 * kFrame);
    EXPECT_TRUE(Unbroken(console::Units()));
    EXPECT_EQ(server.Requests().size(), 1u);
}

TEST_F(LiveTest, GoesBackAndReturnsToLive)
{
    server.on("/live/1.ts", Channel());
    Play(server.url("/live/1.ts"), Watching());
    ASSERT_TRUE(WaitForPictures(300)) << iptv_player_last_error();
    std::uint64_t from = 0;
    const auto back = FirstAfter(
        [&]
        {
            from = console::LastPicture().pts_us;
            EXPECT_EQ(iptv_player_seek_live(-8), 0);
        });
    ASSERT_TRUE(back);
    // At a keyframe near eight seconds earlier; the channel has one every second.
    EXPECT_NEAR(static_cast<double>(back->pts_us), static_cast<double>(from) - 8e6, 1.1e6);
    ASSERT_TRUE(WaitForPictures(50));
    const auto live = FirstAfter([] { EXPECT_EQ(iptv_player_go_live(), 0); });
    ASSERT_TRUE(live);
    EXPECT_GT(live->pts_us, from);
    ASSERT_TRUE(WaitForPictures(50));
    EXPECT_EQ(Stop(), 1);
}

} // namespace
} // namespace player_test
