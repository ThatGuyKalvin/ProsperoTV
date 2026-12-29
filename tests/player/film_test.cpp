// ProsperoTV - Films through the whole player: to the end, drops, seeks, pauses, sound, speed.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_test.h"

#include "iptv_http.h"

#include <memory>
#include <set>
#include <vector>

namespace player_test
{
namespace
{

constexpr std::size_t kFilmPictures = 500; // twenty seconds

class FilmTest : public PlayerTest
{
  protected:
    // Serves a sample at /<name>, and its address.
    std::string Serve(const std::string &name, Reply reply = {})
    {
        reply.body = Fixture(name);
        server.on("/" + name, reply);
        return server.url("/" + name);
    }
    // Serves it at the pace of a real provider, so the player is still downloading while the
    // first half plays. It then moves within the open file; once all of a film has arrived it
    // opens the file again instead, which the tests that call Serve() get.
    std::string ServePaced(const std::string &name)
    {
        Reply reply;
        reply.burst = 400000;
        reply.bytes_per_second = 130000; // the film plays 83,000 a second
        return Serve(name, reply);
    }
    // Serves it with the first request breaking (or, with `stall`, falling silent) half way.
    std::string ServeBroken(const std::string &name, bool stall = false)
    {
        const auto body = Fixture(name);
        server.on("/" + name,
                  [body, stall](const Request &request)
                  {
                      Reply reply;
                      reply.body = body;
                      reply.burst = 400000;
                      reply.bytes_per_second = 400000;
                      const auto half = static_cast<std::int64_t>(body->size() / 2);
                      if (request.offset < half)
                          (stall ? reply.stall_at : reply.drop_at) = half;
                      return reply;
                  });
        return server.url("/" + name);
    }
    // Pauses, and waits a second for pictures that were already on their way to the screen.
    void PauseAndSettle()
    {
        ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_media(1), 0); }));
        ASSERT_TRUE(Until([] { return Media().paused != 0; }));
        Pass(kSecond);
    }
    // A seek of a paused film is done: in the open file, or with the file open again.
    static bool PausedAt(std::uint64_t position_us)
    {
        const auto media = Media();
        return media.available && media.paused && media.position_us == position_us;
    }
    static int SelectAudio(const std::string &language)
    {
        const auto audio = Audio();
        for (unsigned i = 0; i < audio.count; ++i)
            if (language == audio.languages[i])
                return iptv_player_select_audio(audio.tracks[i].pid);
        return -1;
    }
};

std::set<unsigned> ChannelsFrom(std::size_t sound)
{
    std::set<unsigned> channels;
    const auto sounds = console::Sounds();
    for (; sound < sounds.size(); ++sound)
        channels.insert(sounds[sound].channels);
    return channels;
}

// ---- from the start to the end ----

TEST_F(FilmTest, PlaysAnMp4ToItsEnd)
{
    Play(Serve("film.mp4"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_STREQ(iptv_player_last_error(), "");

    std::set<std::uint64_t> decoded;
    for (const auto &unit : console::Units())
        decoded.insert(unit.pts_us);
    EXPECT_EQ(console::Units().size(), kFilmPictures);
    EXPECT_EQ(decoded.size(), kFilmPictures);
    EXPECT_EQ(*decoded.begin(), kFileStart);
    EXPECT_EQ(*decoded.rbegin(), kFileStart + (kFilmPictures - 1) * kFrame);

    const auto pictures = console::Pictures();
    EXPECT_TRUE(InOrder(pictures));
    EXPECT_GE(pictures.size(), kFilmPictures * 9 / 10); // a late one may be skipped
    EXPECT_EQ(pictures.front().pts_us, kFileStart);
    EXPECT_EQ(pictures.back().pts_us, kFileStart + (kFilmPictures - 1) * kFrame);
    // At its own speed: twenty seconds of film take twenty seconds.
    const auto took = pictures.back().at_us - pictures.front().at_us;
    EXPECT_GT(took, 19500000u);
    EXPECT_LT(took, 23000000u);
    EXPECT_EQ(ChannelsFrom(0), std::set<unsigned>{1}); // the English track comes first
    EXPECT_GT(console::Sounds().size(), 900u);         // of 938
}

TEST_F(FilmTest, PlaysAnMkvWithTheSamePictures)
{
    const auto &film = Film("film.mp4");
    Play(Serve("film.mkv"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    ASSERT_EQ(units.size(), film.size());
    // Matroska keeps milliseconds, so only the pictures themselves are the same.
    for (std::size_t i = 0; i < units.size(); ++i)
        ASSERT_EQ(units[i].hash, film[i].hash) << "picture " << i;
}

TEST_F(FilmTest, FollowsARedirect)
{
    Reply elsewhere;
    elsewhere.status = 302;
    elsewhere.location = Serve("film.mp4");
    server.on("/movie/1", elsewhere);
    Play(server.url("/movie/1"));
    EXPECT_TRUE(WaitForPosition(kSecond)) << iptv_player_last_error();
    EXPECT_EQ(Stop(), 1);
}

TEST_F(FilmTest, StartsWhereItWasLeft)
{
    Options options;
    options.start_us = 12 * kSecond + 200000;
    Play(Serve("film.mp4"), options);
    ASSERT_TRUE(WaitForPictures(25));
    EXPECT_EQ(Stop(), 1);
    // The keyframe before it: only seeks in an open file land on the exact picture.
    EXPECT_EQ(console::Pictures().front().pts_us, kFileStart + 12 * kSecond);
}

// ---- the network, shared with the app's downloads ----

// The player brings the network up and down itself; a download of the app's that is still
// running keeps it, and it goes only with its last user.
TEST_F(FilmTest, ThePlayersShutdownLeavesTheNetworkToItsOtherUsers)
{
    Reply list;
    list.body = std::make_shared<const std::string>("#EXTM3U\n");
    server.on("/list.m3u", list);
    const auto url = server.url("/list.m3u");
    std::vector<char> buffer(4096);
    const auto request = [&]
    {
        return iptv::http::GetM3u(url.c_str(), buffer.data(), buffer.size(), buffer.size() - 1,
                                  nullptr, nullptr)
            .status;
    };
    ASSERT_EQ(iptv::http::NetworkInit(), iptv::http::Status::ok); // the download's
    Play(Serve("film.mp4"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(request(), iptv::http::Status::ok);
    iptv::http::NetworkShutdown();
    EXPECT_EQ(request(), iptv::http::Status::not_initialized);
}

// ---- a connection that breaks ----

TEST_F(FilmTest, ResumesAfterADropWithoutLosingAPicture)
{
    const auto &film = Film("film.mp4");
    Play(ServeBroken("film.mp4"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    EXPECT_EQ(units.size(), film.size());
    EXPECT_TRUE(SameUnits(units, film));
    EXPECT_TRUE(InOrder(console::Pictures()));
    // It asked for the rest from the very byte that was missing.
    const auto half = static_cast<std::int64_t>(Fixture("film.mp4")->size() / 2);
    EXPECT_EQ(server.Requests("/film.mp4").back().offset, half);
}

TEST_F(FilmTest, ResumesAfterASilence)
{
    const auto &film = Film("film.mp4");
    Play(ServeBroken("film.mp4", true));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), film.size());
    EXPECT_TRUE(SameUnits(console::Units(), film));
}

TEST_F(FilmTest, ResumesAgainAndAgain)
{
    const auto &film = Film("film.mp4");
    const auto body = Fixture("film.mp4");
    server.on("/film.mp4",
              [body](const Request &request)
              {
                  Reply reply;
                  reply.body = body;
                  reply.drop_at = std::max<std::int64_t>(request.offset, 0) + 300000;
                  reply.burst = 100000;
                  reply.bytes_per_second = 400000;
                  return reply;
              });
    Play(server.url("/film.mp4"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), film.size());
    EXPECT_TRUE(SameUnits(console::Units(), film));
    EXPECT_GE(server.Requests("/film.mp4").size(), 5u);
}

TEST_F(FilmTest, ADropTheServerCannotResumeEndsWithoutWrongPictures)
{
    const auto &film = Film("film.mp4");
    Reply reply;
    reply.ranges = false;
    reply.drop_at = static_cast<std::int64_t>(Fixture("film.mp4")->size() / 2);
    reply.burst = 400000;
    reply.bytes_per_second = 400000;
    Play(Serve("film.mp4", reply));
    EXPECT_LT(Wait(), 0);
    EXPECT_STRNE(iptv_player_last_error(), "");
    EXPECT_TRUE(SameUnits(console::Units(), film));
    EXPECT_GT(console::Units().size(), film.size() / 6);
}

// The start of a reply and its end arrive together: libcurl reports the break in the same pass
// as the data, and tv_http_send() (opengl-ui/ps5/src/tv_http_curl.cpp) then throws that data away
// and calls the request failed. Here every retry ends the same way, so nothing is ever played.
TEST_F(FilmTest, DISABLED_PlaysWhatArrivedTogetherWithADrop)
{
    const auto &film = Film("film.mp4");
    const auto body = Fixture("film.mp4");
    server.on("/film.mp4",
              [body](const Request &request)
              {
                  Reply reply;
                  reply.body = body;
                  reply.drop_at = std::max<std::int64_t>(request.offset, 0) + 300000;
                  return reply;
              });
    Play(server.url("/film.mp4"));
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_TRUE(SameUnits(console::Units(), film));
    EXPECT_EQ(console::Units().size(), film.size());
}

// ---- seeking ----

TEST_F(FilmTest, SeeksForwardAndBackToTheExactPicture)
{
    Play(ServePaced("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    int asked = -1;
    const auto forward = FirstAfter([&] { asked = Seek(12 * kSecond + 400000); });
    EXPECT_EQ(asked, 0);
    ASSERT_TRUE(forward);
    EXPECT_EQ(forward->pts_us, kFileStart + 12 * kSecond + 400000);
    ASSERT_TRUE(WaitForPosition(13 * kSecond));

    const auto back = FirstAfter([] { Seek(3 * kSecond + 200000); });
    ASSERT_TRUE(back);
    EXPECT_EQ(back->pts_us, kFileStart + 3 * kSecond + 200000);
    ASSERT_TRUE(WaitForPictures(30)); // and goes on from there
    EXPECT_EQ(Stop(), 1);
    EXPECT_NEAR(static_cast<double>(Media().position_us + kFileStart),
                static_cast<double>(console::LastPicture().pts_us), 200000.0);
}

TEST_F(FilmTest, PlaysToTheEndAfterASeek)
{
    const auto &film = Film("film.mp4");
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    const auto landed = FirstAfter([] { Seek(15 * kSecond); });
    ASSERT_TRUE(landed);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    std::vector<console::Unit> after;
    for (const auto &unit : console::Units())
        if (unit.decoder == landed->decoder && unit.run == landed->run)
            after.push_back(unit);
    // From a keyframe at or before the target, with nothing missing until the end.
    ASSERT_FALSE(after.empty());
    EXPECT_LE(after.front().pts_us, kFileStart + 15 * kSecond);
    EXPECT_TRUE(SameUnits(after, film, film.size() - after.size()));
}

TEST_F(FilmTest, SeveralQuickSeeksEndAtTheLast)
{
    Play(ServePaced("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    // Some in the same tick, some while the one before is under way.
    for (const auto target : {5, 9, 14})
        ASSERT_TRUE(Do([target] { EXPECT_EQ(Seek(target * kSecond), 0); }));
    ASSERT_TRUE(Do(
        []
        {
            Seek(2 * kSecond);
            Seek(17 * kSecond);
            EXPECT_EQ(Seek(7 * kSecond + 600000), 0);
        }));
    // Whatever was shown on the way, it settles where the last one pointed.
    const auto target = kFileStart + 7 * kSecond + 600000;
    ASSERT_TRUE(Until(
        [&]
        {
            const auto now = console::LastPicture().pts_us;
            return now >= target + kSecond && now < target + 3 * kSecond;
        }))
        << console::LastPicture().pts_us;
    EXPECT_EQ(Stop(), 1);
    const auto pictures = console::Pictures();
    std::size_t first = pictures.size() - 1;
    while (first && pictures[first - 1].run == pictures.back().run &&
           pictures[first - 1].decoder == pictures.back().decoder)
        --first;
    EXPECT_EQ(pictures[first].pts_us, target);
    EXPECT_TRUE(InOrder(pictures, first));
}

TEST_F(FilmTest, SeeksToTheKeyframeWhenItIsFarBeforeTheTarget)
{
    // A keyframe every four seconds; decoding on from it to the exact picture would take long.
    Play(ServePaced("sparse.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    const auto landed = FirstAfter([] { Seek(14 * kSecond + 800000); });
    ASSERT_TRUE(landed);
    EXPECT_EQ(landed->pts_us, kFileStart + 12 * kSecond);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(FilmTest, OpensTheFileAgainForASeekOnceAllOfItArrived)
{
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    const auto landed = FirstAfter([] { Seek(12 * kSecond + 400000); });
    ASSERT_TRUE(landed);
    EXPECT_TRUE(Until([] { return console::Logged("seek reopen"); }));
    EXPECT_EQ(landed->pts_us, kFileStart + 12 * kSecond); // the keyframe before it
    EXPECT_EQ(Stop(), 1);
}

// While the file is being opened again for one seek, iptv_player_seek_media() refuses the next
// with IPTV_STREAM_INVALID_STATE, and the film plays on from the first. A fix here is not enough
// for the viewer: the controls (opengl-ui/src/tv/playback_osd.cpp) mostly drop the press before
// that, because the media state says "not available" during the reopen, and main.cpp ignores the
// refusal.
TEST_F(FilmTest, DISABLED_TakesASeekWhileTheFileIsOpenedAgainForAnother)
{
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    ASSERT_TRUE(Do([] { EXPECT_EQ(Seek(5 * kSecond), 0); }));
    ASSERT_TRUE(Do([] { EXPECT_EQ(Seek(14 * kSecond), 0); }));
    EXPECT_TRUE(
        Until([] { return console::LastPicture().pts_us == kFileStart + 14 * kSecond; }, 5));
    EXPECT_EQ(Stop(), 1);
}

// The same moment with a paused film: playing on is refused too, and the film opens again with
// the pause it had when the seek was asked for.
TEST_F(FilmTest, DISABLED_PlaysOnWhenAskedWhileTheFileIsOpenedAgain)
{
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    PauseAndSettle();
    ASSERT_TRUE(Do([] { EXPECT_EQ(Seek(10 * kSecond), 0); }));
    ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_media(0), 0); }));
    EXPECT_TRUE(Until([] { return console::LastPicture().pts_us > kFileStart + 11 * kSecond; }, 5));
    EXPECT_EQ(Stop(), 1);
}

// A pause outlasts a seek, both within the open file and when it is opened again. At most the
// picture at the new place appears, and the film goes on from it when the viewer plays on.
TEST_F(FilmTest, SeeksWhilePausedAndStaysPaused)
{
    for (const bool paced : {true, false})
    {
        SCOPED_TRACE(paced ? "in the open file" : "opening it again");
        Play(paced ? ServePaced("film.mp4") : Serve("film.mp4"));
        ASSERT_TRUE(WaitForPosition(kSecond));
        PauseAndSettle();
        const auto shown = console::PictureCount();
        ASSERT_TRUE(Do([] { EXPECT_EQ(Seek(10 * kSecond), 0); }));
        ASSERT_TRUE(Until([] { return PausedAt(10 * kSecond); }));
        Pass(3 * kSecond);
        EXPECT_LE(console::PictureCount(), shown + 1);
        EXPECT_TRUE(PausedAt(10 * kSecond));
        ASSERT_TRUE(Do([] { EXPECT_EQ(iptv_player_pause_media(0), 0); }));
        ASSERT_TRUE(WaitForPosition(11 * kSecond));
        EXPECT_EQ(Stop(), 1);
        EXPECT_EQ(console::Pictures()[shown].pts_us, kFileStart + 10 * kSecond);
        console::Reset();
    }
}

TEST_F(FilmTest, SeeksAfterTheConnectionBroke)
{
    Play(ServeBroken("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    const auto landed = FirstAfter([] { Seek(16 * kSecond); });
    ASSERT_TRUE(landed);
    EXPECT_EQ(landed->pts_us, kFileStart + 16 * kSecond);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
}

// ---- pausing and leaving ----

TEST_F(FilmTest, PausesAndGoesOnWithTheNextPicture)
{
    const auto &film = Film("film.mp4");
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(3 * kSecond));
    PauseAndSettle();
    const auto paused_at = console::PictureCount();
    Pass(5 * kSecond);
    EXPECT_EQ(console::PictureCount(), paused_at);
    ASSERT_TRUE(Do([] { iptv_player_pause_media(0); }));
    ASSERT_TRUE(WaitForPictures(25));
    const auto pictures = console::Pictures();
    // The pause skips nothing, but for a picture or two that were late.
    EXPECT_LE(pictures[paused_at].pts_us, pictures[paused_at - 1].pts_us + 3 * kFrame);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_EQ(console::Units().size(), film.size());
    EXPECT_TRUE(SameUnits(console::Units(), film));
}

TEST_F(FilmTest, LeavesPromptlyWhilePlaying)
{
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    const auto asked = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - asked, kPromptly);
    EXPECT_STREQ(iptv_player_last_error(), "");
}

TEST_F(FilmTest, LeavesPromptlyWhileTheServerIsSilent)
{
    Reply reply;
    reply.stall_at = static_cast<std::int64_t>(Fixture("film.mp4")->size() / 4);
    Play(Serve("film.mp4", reply));
    ASSERT_TRUE(WaitForPosition(kSecond));
    // Wait until everything that arrived has been played and it waits for more.
    ASSERT_TRUE(Until([] { return console::Now() > console::LastPicture().at_us + kSecond; }));
    const auto asked = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - asked, kPromptly);
}

TEST_F(FilmTest, LeavesPromptlyBeforeTheServerAnswers)
{
    Reply reply;
    reply.silent = true;
    Play(Serve("film.mp4", reply));
    ASSERT_TRUE(Until([this] { return !server.Requests("/film.mp4").empty(); }));
    const auto asked = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - asked, kPromptly);
    EXPECT_EQ(console::PictureCount(), 0u);
}

// ---- requests that fail ----

TEST_F(FilmTest, SaysWhyTheProviderRefused)
{
    const std::pair<int, const char *> answers[] = {
        {403, "Channel request failed: access denied by the channel provider (HTTP 403)."},
        {404, "Channel request failed: stream is offline or no longer exists (HTTP 404)."},
        {503, "Channel request failed: the channel provider is unavailable (HTTP 503)."},
    };
    for (const auto &[status, message] : answers)
    {
        Reply reply;
        reply.status = status;
        Play(Serve("film.mp4", reply));
        EXPECT_LT(Wait(), 0);
        EXPECT_STREQ(iptv_player_last_error(), message);
    }
    EXPECT_EQ(console::Units().size(), 0u);
}

TEST_F(FilmTest, SaysThatNothingAnswers)
{
    const auto url = Serve("film.mp4");
    server.Refuse();
    Play(url);
    EXPECT_LT(Wait(), 0);
    EXPECT_EQ(
        std::string(iptv_player_last_error()).find("Channel request failed: connection failed"), 0u)
        << iptv_player_last_error();
}

// ---- another address of the same provider ----

TEST_F(FilmTest, MovesToTheNextAddressWhenTheFirstGoesAway)
{
    const auto &film = Film("film.mp4");
    StreamServer second;
    Reply whole;
    whole.body = Fixture("film.mp4");
    second.on("/film.mp4", whole);
    // Slow enough that the first address still has something left to send.
    Reply slow;
    slow.burst = 500000;
    slow.bytes_per_second = 100000;
    const auto url = Serve("film.mp4", slow);
    const std::string first_address = server.origin(), second_address = second.origin();
    const char *addresses[] = {first_address.c_str(), second_address.c_str()};
    iptv_player_set_origin_aliases(addresses, 2);
    Play(url);
    ASSERT_TRUE(WaitForPosition(kSecond));
    server.Refuse();
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), film.size());
    EXPECT_TRUE(SameUnits(console::Units(), film));
    char moved[256] = {};
    EXPECT_NE(iptv_player_hop_url(moved, sizeof(moved)), 0u);
    EXPECT_EQ(std::string(moved), second.url("/film.mp4"));
    ASSERT_FALSE(second.Requests("/film.mp4").empty());
    EXPECT_GT(second.Requests("/film.mp4").front().offset, 0);
}

TEST_F(FilmTest, StaysAtItsAddressWhenTheFilmIsRefused)
{
    StreamServer second;
    Reply missing;
    missing.status = 404;
    const auto url = Serve("film.mp4", missing);
    const std::string first_address = server.origin(), second_address = second.origin();
    const char *addresses[] = {first_address.c_str(), second_address.c_str()};
    iptv_player_set_origin_aliases(addresses, 2);
    Play(url);
    EXPECT_LT(Wait(), 0);
    EXPECT_TRUE(second.Requests().empty());
    char moved[256] = {};
    EXPECT_EQ(iptv_player_hop_url(moved, sizeof(moved)), 0u);
}

// ---- sound and speed ----

TEST_F(FilmTest, ChangesTheSoundTrackWhilePlaying)
{
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(kSecond));
    ASSERT_EQ(Audio().count, 2u);
    EXPECT_EQ(ChannelsFrom(0), std::set<unsigned>{1});
    int asked = -1;
    ASSERT_TRUE(Do([&] { asked = SelectAudio("spa"); }));
    EXPECT_EQ(asked, 0);
    ASSERT_TRUE(Until([] { return !Audio().pending && ChannelsFrom(0).count(2); }));
    const auto changed = console::Sounds().size();
    ASSERT_TRUE(Until([changed] { return console::Sounds().size() > changed + 50; }));
    EXPECT_EQ(ChannelsFrom(changed), std::set<unsigned>{2});
    ASSERT_TRUE(WaitForPictures(25));
    EXPECT_EQ(Stop(), 1);
    EXPECT_TRUE(InOrder(console::Pictures()));
}

TEST_F(FilmTest, KeepsASoundTrackChosenWhilePaused)
{
    for (const bool paced : {true, false})
    {
        SCOPED_TRACE(paced ? "in the open file" : "opening it again");
        Play(paced ? ServePaced("film.mp4") : Serve("film.mp4"));
        ASSERT_TRUE(WaitForPosition(kSecond));
        PauseAndSettle();
        // The seek may come before the paused player has applied the choice; it stays.
        ASSERT_TRUE(Do(
            []
            {
                EXPECT_EQ(SelectAudio("spa"), 0);
                EXPECT_EQ(Seek(10 * kSecond), 0);
            }));
        ASSERT_TRUE(Until([] { return PausedAt(10 * kSecond); }));
        ASSERT_TRUE(Do([] { iptv_player_pause_media(0); }));
        ASSERT_TRUE(WaitForPosition(12 * kSecond));
        const auto audio = Audio();
        EXPECT_FALSE(audio.pending);
        EXPECT_EQ(ChannelsFrom(console::Sounds().size() - 20), std::set<unsigned>{2});
        EXPECT_EQ(Stop(), 1);
        console::Reset();
    }
}

TEST_F(FilmTest, PlaysAtTwiceTheSpeed)
{
    Play(Serve("film.mp4"));
    ASSERT_TRUE(WaitForPosition(2 * kSecond));
    ASSERT_TRUE(FirstAfter([] { EXPECT_EQ(iptv_player_set_speed(200), 0); }));
    ASSERT_TRUE(Until([] { return Media().position_us >= 5 * kSecond; }));
    const auto from = Media().position_us, started = console::Now();
    ASSERT_TRUE(Until([from] { return Media().position_us >= from + 8 * kSecond; }));
    const auto took = console::Now() - started;
    // Four seconds; a busy PC may take longer to show fifty pictures a second, but not eight.
    EXPECT_GT(took, 3500000u);
    EXPECT_LT(took, 6500000u);
    EXPECT_EQ(Media().speed_percent, 200u);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
}

} // namespace
} // namespace player_test
