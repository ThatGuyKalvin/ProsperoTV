// ProsperoTV - CMAF framing and progressive delivery over the real player HTTP path.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_cmaf.h"
#include "player_test.h"

#include <algorithm>
#include <ctime>
#include <filesystem>

namespace player_test
{
namespace
{
using namespace iptv::dash;
using View = ChunkFramer::Bytes;
using State = ChunkFramer::State;

View BytesOf(std::string_view s)
{
    return {reinterpret_cast<const std::uint8_t *>(s.data()), s.size()};
}

std::string Word(unsigned n)
{
    std::string result;
    for (int shift = 24; shift >= 0; shift -= 8)
        result += static_cast<char>(n >> shift);
    return result;
}

std::string Box(std::string name, std::string body = {}, bool extended = false)
{
    const auto count = static_cast<unsigned>(body.size()) + (extended ? 16 : 8);
    return extended ? Word(1) + name + Word(0) + Word(count) + body : Word(count) + name + body;
}

TEST(DashCmaf, SplitHeadersPayloadsAndInterveningBoxes)
{
    const auto first = Box("moof", "a", true) + Box("free", "pad") + Box("emsg", "event") +
                       Box("mdat", "data", true);
    const auto second = Box("moof", "b") + Box("mdat", "more");
    const auto prefix = Box("styp") + Box("sidx") + Box("prft") + first;
    ChunkFramer reader;
    View chunk;
    for (auto byte : BytesOf(prefix).first(prefix.size() - 1))
    {
        ASSERT_TRUE(reader.feed({&byte, 1}));
        ASSERT_EQ(reader.next(chunk), State::need_input);
        EXPECT_FALSE(reader.finished());
    }
    ASSERT_TRUE(reader.feed(BytesOf(prefix.substr(prefix.size() - 1) + Box("skip") + second)));
    ASSERT_EQ(reader.next(chunk), State::ready);
    EXPECT_TRUE(std::ranges::equal(chunk, BytesOf(first)));
    reader.commit();
    ASSERT_EQ(reader.next(chunk), State::ready);
    EXPECT_TRUE(std::ranges::equal(chunk, BytesOf(second)));
    reader.commit();
    EXPECT_EQ(reader.next(chunk), State::need_input);
    EXPECT_TRUE(reader.finished());
    reader.restart();
    EXPECT_FALSE(reader.finished());
    EXPECT_TRUE(reader.feed(BytesOf(prefix)));
    EXPECT_EQ(reader.next(chunk), State::need_input);
    EXPECT_FALSE(reader.feed(BytesOf("changed")));
}

TEST(DashCmaf, RejectsAmbiguousOrUnboundedBoxesAndTruncatedTails)
{
    View chunk;
    for (const auto &bad :
         {Box("mdat", "x"), Box("moof") + Box("moof"), Box("moov"), Word(0) + "mdat",
          Word(7) + "moof", Word(1) + "mdat" + Word(0) + Word(13),
          Word(ChunkFramer::max_bytes + 1) + "moof"})
    {
        ChunkFramer reader;
        ASSERT_TRUE(reader.feed(BytesOf(bad)));
        EXPECT_EQ(reader.next(chunk), State::invalid);
        EXPECT_FALSE(reader.finished());
    }
    ChunkFramer reader;
    ASSERT_TRUE(reader.feed(BytesOf(Box("moof") + Box("mdat", "x") + Box("free").substr(0, 5))));
    ASSERT_EQ(reader.next(chunk), State::ready);
    reader.commit();
    EXPECT_EQ(reader.next(chunk), State::need_input);
    EXPECT_FALSE(reader.finished());
}

TEST(DashCmaf, EligibilityUsesTheSelectedBaseAndDoesNotMoveTheLiveEdge)
{
    Manifest m;
    std::string error;
    const auto xml =
        R"(<MPD type="dynamic"><BaseURL>one/</BaseURL><BaseURL availabilityTimeOffset="1.5"
        availabilityTimeComplete="false">two/</BaseURL><Period><AdaptationSet contentType="video">
        <SegmentTemplate duration="6" media="part-$Number$.m4s" availabilityTimeOffset="0.5"/>
        <Representation id="video"/></AdaptationSet></Period></MPD>)";
    ASSERT_TRUE(Parse(xml, "https://example.invalid/channel.mpd", m, error)) << error;
    const auto &v = m.periods.front().tracks.front();
    ASSERT_EQ(v.routes.size(), 2u);
    const auto ref = v.next(0, second);
    ASSERT_TRUE(ref);
    EXPECT_TRUE(v.routes[0].complete);
    EXPECT_FALSE(v.routes[1].complete);
    EXPECT_FALSE(Available(v.routes[0], *ref, 4 * second));
    EXPECT_TRUE(Available(v.routes[1], *ref, 4 * second));
    EXPECT_FALSE(FindStart(v, nullptr, 0, 4 * second - 1, 0, startup_us));
    const auto start = FindStart(v, nullptr, 0, 4 * second, 0, startup_us);
    ASSERT_TRUE(start);
    EXPECT_EQ(start->video.end_us, 6 * second);
}

TEST(DashCmaf, ResponseLimitsIncludePreviouslyConsumedBoxes)
{
    View chunk;
    ChunkFramer metadata;
    for (unsigned i = 0; i < 4096; ++i)
    {
        ASSERT_TRUE(metadata.feed(BytesOf(Box("free"))));
        ASSERT_EQ(metadata.next(chunk), State::need_input);
    }
    ASSERT_TRUE(metadata.feed(BytesOf(Box("moof"))));
    EXPECT_EQ(metadata.next(chunk), State::invalid);
    ChunkFramer reader;
    const auto pair = Box("moof", "h") + Box("mdat", "x");
    for (unsigned i = 0; i < 512; ++i)
    {
        ASSERT_TRUE(reader.feed(BytesOf(pair)));
        ASSERT_EQ(reader.next(chunk), State::ready);
        reader.commit();
    }
    ASSERT_TRUE(reader.feed(BytesOf(pair)));
    EXPECT_EQ(reader.next(chunk), State::invalid);
}

const std::string video = "/chunk-stream0-00001.m4s", audio = "/chunk-stream1-00001.m4s";

std::size_t Boundary(const std::string &data, unsigned count)
{
    for (std::size_t at = 0; at + 8 <= data.size();)
    {
        unsigned size = 0;
        for (unsigned i = 0; i < 4; ++i)
            size = (size << 8) | static_cast<unsigned char>(data[at + i]);
        if (size < 8 || size > data.size() - at)
            break;
        if (data.compare(at + 4, 4, "mdat") == 0 && !--count)
            return at + size;
        at += size;
    }
    return 0;
}

// Split real FFmpeg media at mdat boundaries. The audio URLs each contain
// two chunks and the video URLs one, with different clocks and start numbers.
class DashSubsegments : public PlayerTest
{
  protected:
    static std::string videoUrl(unsigned parent, unsigned sub)
    {
        return "/v-" + std::to_string(5 + parent) + "-" + (sub < 10 ? "0" : "") +
               std::to_string(sub) + ".m4s";
    }
    static std::string audioUrl(unsigned parent, unsigned sub)
    {
        return "/a-" +
               std::to_string(parent == 0   ? 0
                              : parent == 1 ? 284672
                                            : 572416) +
               "-" + std::to_string(sub) + ".m4s";
    }

    void files()
    {
        for (unsigned track : {0u, 1u})
        {
            Reply init;
            init.body = Fixture("dash-parts/init-stream" + std::to_string(track) + ".m4s");
            server.on(track ? "/a.mp4" : "/v.mp4", init);
            for (unsigned parent = 0; parent < (track ? 3u : 2u); ++parent)
            {
                const auto data = Fixture("dash-parts/chunk-stream" + std::to_string(track) +
                                          "-0000" + std::to_string(parent + 1) + ".m4s");
                const unsigned count = parent == 2 ? 1u : track ? 6u : 12u;
                std::size_t begin = 0;
                for (unsigned n = 0; n < count; ++n)
                {
                    const auto end =
                        n + 1 == count ? data->size() : Boundary(*data, (n + 1) * (track ? 2 : 1));
                    ASSERT_GT(end, begin);
                    Reply r;
                    r.body = std::make_shared<const std::string>(data->substr(begin, end - begin));
                    r.chunked = n % 2 == 0;
                    const auto name = track ? audioUrl(parent, n) : videoUrl(parent, n);
                    server.on(name, r);
                    if (!track && !parent && n == 7)
                        interrupted = r.body;
                    begin = end;
                }
            }
        }
    }

    static std::string
    manifest(std::string attrs = R"(type="static" mediaPresentationDuration="PT12S")")
    {
        return "<MPD " + attrs + R"(><Period start="PT0S">
        <AdaptationSet contentType="video" codecs="avc1.64000c" frameRate="25">
        <SegmentTemplate duration="6" k="12" startNumber="5" initialization="v.mp4"
            media="v-$Number$-$SubNumber%02d$.m4s"/>
        <Representation id="v" bandwidth="525000" width="320" height="180"/></AdaptationSet>
        <AdaptationSet contentType="audio" codecs="mp4a.40.2">
        <Representation id="a" bandwidth="64000">
          <SegmentTemplate initialization="a.mp4" media="a-$Time$-$SubNumber$.m4s" timescale="48000">
            <SegmentTimeline><S t="0" d="284672" k="6"/><S d="287744" k="6"/>
            <S d="4096" k="1"/></SegmentTimeline>
          </SegmentTemplate></Representation></AdaptationSet>
        </Period></MPD>)";
    }

    void watch(bool live = false)
    {
        const auto url = server.url("/sub.mpd");
        Options options;
        options.live = live;
        options.authorization = "test-channel";
        Play(url, options);
    }

    void checkVideo(unsigned repeated = 12)
    {
        const auto units = console::Units();
        ASSERT_EQ(units.size(), 300u);
        EXPECT_TRUE(Unbroken(units));
        EXPECT_TRUE(InOrder(console::Pictures()));
        EXPECT_EQ(units.front().decoder, units.back().decoder);
        EXPECT_GT(console::Sounds().size(), 540u);
        EXPECT_EQ(server.Requests("/v.mp4").size(), 1u);
        EXPECT_EQ(server.Requests("/a.mp4").size(), 1u);
        for (unsigned parent = 0; parent < 2; ++parent)
        {
            for (unsigned n = 0; n < 12; ++n)
                EXPECT_EQ(server.Requests(videoUrl(parent, n)).size(),
                          !parent && repeated == n ? 2u : 1u);
            for (unsigned n = 0; n < 6; ++n)
                EXPECT_EQ(server.Requests(audioUrl(parent, n)).size(), 1u);
        }
        for (const auto &r : server.Requests())
            EXPECT_EQ(r.authorization, "test-channel");
    }
    Bytes interrupted;
};

TEST_F(DashSubsegments, PrefetchOnlyTheNextPublishedPartWithinItsParent)
{
    Manifest mpd;
    std::string error;
    ASSERT_TRUE(Parse(manifest(), server.url("/sub.mpd"), mpd, error)) << error;
    const auto &track = mpd.periods.front().tracks.front();
    const auto first = track.next(0, 12 * second);
    ASSERT_TRUE(first);
    const auto next = track.next(first->end_us, 12 * second);
    ASSERT_TRUE(next);
    EXPECT_TRUE(FollowingPart(track, *first, 0, next->end_us - 1).empty());
    EXPECT_EQ(FollowingPart(track, *first, 0, next->end_us), server.url(videoUrl(0, 1)));
    EXPECT_TRUE(FollowingPart(track, *first, track.routes.size(), next->end_us).empty());
    const auto last = track.next(6 * second - 1, 12 * second);
    ASSERT_TRUE(last);
    EXPECT_TRUE(FollowingPart(track, *last, 0, 12 * second).empty());
    auto whole = *first;
    whole.parts = 0;
    EXPECT_TRUE(FollowingPart(track, whole, 0, 12 * second).empty());
}

TEST_F(DashSubsegments, IndependentUrlsPlayUnevenPartsOnOneClock)
{
    files();
    Reply r;
    r.body = std::make_shared<const std::string>(manifest());
    server.on("/sub.mpd", r);
    watch();
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    checkVideo();
}

TEST_F(DashSubsegments, DashTimeshiftReplaysSubNumbersWithoutRefetchingParts)
{
    files();
    Reply r;
    r.body = std::make_shared<const std::string>(manifest());
    server.on("/sub.mpd", r);
    watch(true);
    ASSERT_TRUE(WaitForPictures(160));
    const auto first = FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); });
    ASSERT_TRUE(first);
    EXPECT_LT(first->pts_us, 120000u);
    ASSERT_TRUE(WaitForPictures(165));
    EXPECT_EQ(Stop(), 1);
    const auto units = console::Units();
    const auto replay =
        std::find_if(units.begin(), units.end(), [&](const auto &unit)
                     { return unit.decoder == first->decoder && unit.run == first->run; });
    ASSERT_GE(replay - units.begin(), 150);
    ASSERT_GE(units.end() - replay, 150);
    EXPECT_TRUE(replay->keyframe);
    for (unsigned i = 0; i < 150; ++i)
    {
        ASSERT_EQ(units[i].pts_us, replay[i].pts_us);
        ASSERT_EQ(units[i].hash, replay[i].hash);
    }
    for (unsigned i = 0; i < 12; ++i)
        EXPECT_EQ(server.Requests(videoUrl(0, i)).size(), 1u);
    for (unsigned i = 0; i < 6; ++i)
        EXPECT_EQ(server.Requests(audioUrl(0, i)).size(), 1u);
}

TEST_F(DashSubsegments, RetryOnlyTheMissingPart)
{
    files();
    Reply r;
    r.body = std::make_shared<const std::string>(manifest());
    server.on("/sub.mpd", r);
    server.on(videoUrl(0, 7),
              [this](const Request &request)
              {
                  Reply reply;
                  reply.body = interrupted;
                  if (request.count == 1)
                      reply.drop_at = interrupted->size() / 2;
                  return reply;
              });
    watch();
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    checkVideo(7);
}

TEST_F(DashSubsegments, RefreshDoesNotReplayPreviouslyDeliveredParts)
{
    files();
    server.on(
        "/sub.mpd",
        [](const Request &request)
        {
            Reply r;
            const auto live =
                R"(type="dynamic" minimumUpdatePeriod="PT0.25S" mediaPresentationDuration="PT6S")";
            r.body = std::make_shared<const std::string>(request.count == 1 ? manifest(live)
                                                                            : manifest());
            return r;
        });
    watch(true);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests("/sub.mpd").size(), 2u);
    checkVideo();
}

TEST_F(DashSubsegments, AFailedPartSkipsDependentPicturesUntilTheNextKeyframe)
{
    files();
    Reply r;
    r.body = std::make_shared<const std::string>(manifest());
    server.on("/sub.mpd", r);
    Reply missing;
    missing.status = 404;
    server.on(videoUrl(0, 7), missing);
    watch();
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(videoUrl(0, 7)).size(), 3u);
    EXPECT_EQ(server.Requests(videoUrl(0, 0)).size(), 1u);
    EXPECT_TRUE(server.Requests(videoUrl(0, 8)).empty());
    EXPECT_EQ(server.Requests(videoUrl(1, 0)).size(), 1u);
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_GE(console::LastPicture().pts_us, 11 * kSecond);
}

TEST_F(DashSubsegments, StartsInsideAParentOnlyAtAnIndependentPart)
{
    Reply init;
    init.body = Fixture("dash/init-stream0.m4s");
    server.on("/v.mp4", init);
    for (unsigned i = 0; i < 6; ++i)
    {
        Reply r;
        r.body = Fixture("dash/chunk-stream0-0000" + std::to_string(i + 1) + ".m4s");
        server.on("/p" + std::to_string(i), r);
    }
    Reply index;
    index.body = std::make_shared<const std::string>(R"(<MPD mediaPresentationDuration="PT6S">
       <Period><AdaptationSet contentType="video" frameRate="25"><Representation id="v">
       <SegmentTemplate duration="6" initialization="v.mp4" k="6" media="p$SubNumber$"/>
       <SegmentSequenceProperties sapType="1" cadence="2"/>
       </Representation></AdaptationSet></Period></MPD>)");
    server.on("/sub.mpd", index);
    Options options;
    options.start_us = 2440000;
    Play(server.url("/sub.mpd"), options);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_TRUE(server.Requests("/p0").empty());
    EXPECT_TRUE(server.Requests("/p1").empty());
    EXPECT_EQ(server.Requests("/p2").size(), 1u);
    const auto units = console::Units();
    ASSERT_EQ(units.size(), 100u);
    EXPECT_TRUE(units.front().keyframe);
    EXPECT_EQ(units.front().pts_us, 2 * kSecond);
    EXPECT_TRUE(Unbroken(units));
}

TEST_F(DashSubsegments, NearLiveEdgeOpensOnlyPublishedParts)
{
    files();
    const auto now = std::time(nullptr) - 3;
    char stamp[40];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    Reply r;
    r.body = std::make_shared<const std::string>(manifest(
        std::string(R"(type="dynamic" minimumUpdatePeriod="PT0.25S" availabilityStartTime=")") +
        stamp + "\""));
    server.on("/sub.mpd", r);
    watch(true);
    ASSERT_TRUE(WaitForPictures(12)) << iptv_player_last_error();
    EXPECT_TRUE(server.Requests(videoUrl(0, 11)).empty());
    EXPECT_EQ(server.Requests(videoUrl(0, 0)).size(), 1u);
    EXPECT_FALSE(console::Sounds().empty());
    EXPECT_EQ(Stop(), 1);
}

class DashParts : public PlayerTest
{
  protected:
    std::string serve(bool live = false, const std::string &folder = "dash-parts",
                      bool mirror = false)
    {
        for (const auto &entry :
             std::filesystem::directory_iterator("build/player-tests/fixtures/" + folder))
        {
            const auto file = entry.path().filename().string();
            if (entry.path().extension() != ".m4s")
                continue;
            Reply r;
            r.body = Fixture(folder + "/" + file);
            r.chunked = true;
            server.on("/" + file, r);
        }
        auto xml = *Fixture(folder + "/index.mpd");
        if (mirror)
        {
            xml.insert(xml.find("<SegmentTemplate "),
                       "<BaseURL>./</BaseURL><BaseURL>backup/</BaseURL>");
            for (const std::string &name : {std::string("/init-stream0.m4s"), video})
            {
                Reply r;
                r.body = Fixture(folder + name);
                server.on("/backup" + name, r);
            }
        }
        const std::string marker = "<SegmentTemplate ";
        const std::string flags =
            R"(availabilityTimeComplete="false" availabilityTimeOffset="5.5" )";
        for (std::size_t i = 0; (i = xml.find(marker, i)) != xml.npos;)
        {
            i += marker.size();
            xml.insert(i, flags);
            i += flags.size();
        }
        if (live)
        {
            const auto time = std::time(nullptr) - 3;
            char stamp[40];
            std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&time));
            xml.replace(
                xml.find("type=\"static\""), 13,
                std::string(
                    "type=\"dynamic\" minimumUpdatePeriod=\"PT1S\" availabilityStartTime=\"") +
                    stamp + "\"");
        }
        Reply r;
        r.body = std::make_shared<const std::string>(xml);
        server.on("/parts.mpd", r);
        return server.url("/parts.mpd");
    }

    void hold(const std::string &name, const std::shared_ptr<std::atomic<bool>> &release,
              unsigned pairs)
    {
        Reply r;
        r.chunked = true;
        r.body = Fixture("dash-parts" + name);
        r.stall_at = Boundary(*r.body, pairs);
        ASSERT_GT(r.stall_at, 0);
        r.release = release;
        server.on(name, r);
    }
};

TEST_F(DashParts, PlaysBeforeEitherResponseCompletesAndResumesWithoutDuplicates)
{
    const auto url = serve();
    auto gate = std::make_shared<std::atomic<bool>>(false);
    hold(video, gate, 7);
    hold(audio, gate, 7);
    Play(url);
    const bool started = WaitForPictures(15);
    const auto heard = console::Sounds().size();
    const auto requests = server.Requests(video).size();
    gate->store(true);
    ASSERT_TRUE(started) << iptv_player_last_error();
    EXPECT_GT(heard, 0u);
    EXPECT_EQ(requests, 1u);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(audio).size(), 1u);
    EXPECT_EQ(server.Requests(video).size(), 1u);
    const auto units = console::Units();
    EXPECT_GE(units.size(), 300u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_GT(console::Sounds().size(), 540u);
}

TEST_F(DashParts, OpensAnIncompleteLiveSegmentAndCancelsBlockedReads)
{
    const auto url = serve(true);
    auto gate = std::make_shared<std::atomic<bool>>(false);
    hold(video, gate, 7);
    hold(audio, gate, 7);
    Options options;
    options.live = true;
    const auto began = console::Now();
    Play(url, options);
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    EXPECT_LT(console::Now() - began, 2 * kSecond);
    const auto at = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - at, kPromptly);
    gate->store(true);
}

TEST_F(DashParts, DashTimeshiftRewindsWhileBothLiveResponsesAreStillOpen)
{
    const auto url = serve(true);
    auto gate = std::make_shared<std::atomic<bool>>(false);
    hold(video, gate, 7);
    hold(audio, gate, 7);
    Options options;
    options.live = true;
    Play(url, options);
    ASSERT_TRUE(WaitForPictures(25));
    const auto back = FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); });
    ASSERT_TRUE(back);
    EXPECT_LT(back->pts_us, 120000u);
    ASSERT_TRUE(WaitForPictures(12));
    EXPECT_EQ(server.Requests(video).size(), 1u);
    EXPECT_EQ(server.Requests(audio).size(), 1u);
    gate->store(true);
    ASSERT_TRUE(WaitForPictures(100));
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashParts, SingleFrameChunksHandleBFramesAndAudioEncoderDelay)
{
    const auto url = serve(false, "dash-frames");
    Play(url);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(video).size(), 1u);
    EXPECT_EQ(server.Requests(audio).size(), 1u);
    const auto units = console::Units();
    EXPECT_GE(units.size(), 150u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_GT(console::Sounds().size(), 260u);
}

TEST_F(DashParts, ShortAudioPrefixDoesNotReleaseBufferedVideo)
{
    const auto url = serve();
    auto gate = std::make_shared<std::atomic<bool>>(false);
    hold(audio, gate, 1);
    Play(url);
    ASSERT_TRUE(Until([&] { return !server.Requests(audio).empty(); }, 3));
    Pass(kSecond);
    EXPECT_TRUE(console::Units().empty());
    EXPECT_TRUE(console::Sounds().empty());
    EXPECT_EQ(server.Requests(video).size(), 1u);
    gate->store(true);
    ASSERT_TRUE(WaitForPictures(15)) << iptv_player_last_error();
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashParts, BaseUrlCanAdvertiseProgressiveDeliveryForAnExplicitSegment)
{
    serve();
    Reply manifest;
    manifest.body = std::make_shared<const std::string>(
        R"(<MPD mediaPresentationDuration="PT6S"><Period><AdaptationSet contentType="video">
        <Representation id="video" frameRate="25"><BaseURL availabilityTimeComplete="false">./</BaseURL>
        <SegmentList duration="6"><Initialization sourceURL="init-stream0.m4s"/>
        <SegmentURL media="chunk-stream0-00001.m4s"/></SegmentList></Representation>
        </AdaptationSet></Period></MPD>)");
    server.on("/list.mpd", manifest);
    const auto gate = std::make_shared<std::atomic<bool>>(false);
    hold(video, gate, 7);
    Play(server.url("/list.mpd"));
    ASSERT_TRUE(WaitForPictures(10)) << iptv_player_last_error();
    gate->store(true);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(console::Units().size(), 150u);
    EXPECT_EQ(server.Requests(video).size(), 1u);
}

TEST_F(DashParts, SwitchAudioMidSegmentWithoutRestartingVideo)
{
    const auto url = serve();
    Play(url);
    ASSERT_TRUE(WaitForPictures(48));
    const auto menu = Audio();
    ASSERT_EQ(menu.count, 2u);
    const auto spanish = menu.tracks[1].pid;
    ASSERT_EQ(iptv_player_select_audio(spanish), IPTV_STREAM_OK);
    ASSERT_TRUE(Until([&] { return !Audio().pending || !Running(); }, 3));
    EXPECT_EQ(Audio().selected_pid, spanish);
    EXPECT_EQ(Audio().result, IPTV_STREAM_OK);
    ASSERT_TRUE(WaitForPictures(25));
    ASSERT_FALSE(console::Sounds().empty());
    EXPECT_EQ(console::Sounds().back().channels, 2u);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(video).size(), 1u);
    EXPECT_EQ(server.Requests("/chunk-stream2-00001.m4s").size(), 1u);
    const auto units = console::Units();
    ASSERT_GE(units.size(), 300u);
    EXPECT_TRUE(Unbroken(units));
    EXPECT_EQ(units.front().decoder, units.back().decoder);
}

TEST_F(DashParts, AbsoluteSampleOffsetsFailBeforePublishing)
{
    const auto url = serve();
    auto data = *Fixture("dash-parts" + video);
    const auto tfhd = data.find("tfhd");
    ASSERT_NE(tfhd, data.npos);
    data[tfhd + 7] |= 1;
    Reply malformed;
    malformed.body = std::make_shared<const std::string>(data);
    server.on(video, malformed);
    Play(url);
    EXPECT_LT(Wait(), 0);
    EXPECT_TRUE(console::Units().empty());
    EXPECT_TRUE(console::Sounds().empty());
}

TEST_F(DashParts, ARejectedFirstChunkCanUseAMirror)
{
    const auto url = serve(false, "dash-parts", true);
    Reply malformed;
    malformed.body = std::make_shared<const std::string>(Box("mdat", "no moof"));
    server.on(video, malformed);
    Play(url);
    ASSERT_TRUE(WaitForPictures(15)) << iptv_player_last_error();
    EXPECT_EQ(Stop(), 1);
    EXPECT_EQ(server.Requests(video).size(), 1u);
    EXPECT_EQ(server.Requests("/backup" + video).size(), 1u);
}

TEST_F(DashParts, CleanShortBodyAtAChunkBoundaryStillNeedsTheSuffix)
{
    const auto url = serve();
    const auto normal = Fixture("dash-parts" + audio);
    const auto short_body =
        std::make_shared<const std::string>(normal->substr(0, Boundary(*normal, 7)));
    ASSERT_LT(short_body->size(), normal->size());
    server.on(audio,
              [=](const Request &request)
              {
                  Reply r;
                  r.chunked = true;
                  r.body = request.count == 1 ? short_body : normal;
                  return r;
              });
    Play(url);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(audio).size(), 2u);
    EXPECT_EQ(server.Requests(video).size(), 1u);
    EXPECT_TRUE(Unbroken(console::Units()));
    EXPECT_GT(console::Sounds().size(), 540u);
    EXPECT_LT(console::Sounds().size(), 575u);
}

TEST_F(DashParts, ANewDecodeTimelineCannotBeSplicedIntoAParent)
{
    const auto url = serve();
    auto data = *Fixture("dash-parts" + video);
    const auto tfdt = data.find("tfdt", Boundary(data, 7));
    ASSERT_NE(tfdt, data.npos);
    ASSERT_EQ(data[tfdt + 4], 1);
    data[tfdt + 14] ^= 4; // Change decode time by 80 ms, leaving the bytes otherwise well formed.
    Reply malformed;
    malformed.body = std::make_shared<const std::string>(data);
    server.on(video, malformed);
    Play(url);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    const auto units = console::Units();
    EXPECT_FALSE(units.empty());
    EXPECT_TRUE(std::none_of(units.begin(), units.end(), [](const auto &unit)
                             { return unit.pts_us >= 4 * kSecond && unit.pts_us < 6 * kSecond; }));
    EXPECT_GE(console::LastPicture().pts_us, 11 * kSecond);
    EXPECT_EQ(server.Requests(video).size(), 1u);
}

TEST_F(DashParts, RetriedResponseMustReplayAcceptedBytesExactly)
{
    const auto url = serve();
    const auto original = Fixture("dash-parts" + video);
    const auto offset = Boundary(*original, 6);
    ASSERT_GT(offset, 0u);
    auto gate = std::make_shared<std::atomic<bool>>(false);
    server.on(video,
              [=](const Request &request)
              {
                  Reply r;
                  r.body = original;
                  if (request.count == 1)
                  {
                      r.release = gate;
                      r.stall_at = offset;
                      r.drop_at = offset + 4;
                  }
                  return r;
              });
    Play(url);
    ASSERT_TRUE(WaitForPictures(8)) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(video).size(), 1u);
    gate->store(true);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(video).size(), 2u);
    const auto units = console::Units();
    EXPECT_GE(units.size(), 300u);
    EXPECT_TRUE(Unbroken(units));
}

TEST_F(DashParts, ChangedPrefixRecoversAtNextIndependentSegment)
{
    const auto url = serve(false, "dash-parts", true);
    const auto original = Fixture("dash-parts" + video);
    auto changed = *original;
    const auto where = changed.find("mdat");
    ASSERT_NE(where, changed.npos);
    changed[where + 13] ^= 1;
    const auto offset = Boundary(*original, 7);
    ASSERT_GT(offset, 0u);
    auto gate = std::make_shared<std::atomic<bool>>(false);
    server.on(video,
              [=](const Request &request)
              {
                  Reply r;
                  if (request.count == 1)
                  {
                      r.body = original;
                      r.release = gate;
                      r.stall_at = offset;
                      r.drop_at = offset + 7;
                  }
                  else
                      r.body = std::make_shared<const std::string>(changed);
                  return r;
              });
    Play(url);
    ASSERT_TRUE(WaitForPictures(8)) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(video).size(), 1u);
    gate->store(true);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_EQ(server.Requests(video).size(), 2u);
    const auto units = console::Units();
    ASSERT_FALSE(units.empty());
    EXPECT_EQ(units.front().pts_us, 0u);
    EXPECT_GE(console::LastPicture().pts_us, 11 * kSecond);
    EXPECT_TRUE(InOrder(console::Pictures()));
    EXPECT_LT(units.size(), 275u);
    EXPECT_TRUE(server.Requests("/backup" + video).empty());
    EXPECT_TRUE(server.Requests("/backup/init-stream0.m4s").empty());
}
} // namespace
} // namespace player_test
