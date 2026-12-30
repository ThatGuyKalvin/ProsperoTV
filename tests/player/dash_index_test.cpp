// ProsperoTV - DASH manifest and playable interval regressions.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include <gtest/gtest.h>
#include <algorithm>

namespace iptv::dash
{
namespace
{
constexpr auto url = "https://example.invalid/live/index.mpd?signature=one";

std::string Document(const std::string &address, const std::string &attributes = {})
{
    return "<MPD " + attributes + R"(><Period><AdaptationSet contentType="video">
    <Representation id="v" bandwidth="3000">)" +
           address + "</Representation></AdaptationSet></Period></MPD>";
}

TEST(DashSubNumber, InheritedCountAndOverridesPreserveParentAddresses)
{
    constexpr auto xml = R"(<MPD><Period start="PT2S"><AdaptationSet contentType="video">
     <SegmentSequenceProperties sapType="1" cadence="2"/>
     <SegmentTemplate timescale="100" k="4" startNumber="7" presentationTimeOffset="9007199254740993"
         media="$RepresentationID$/$Time$/$Number%04d$-$SubNumber%02d$-$$.m4s">
        <SegmentTimeline><S t="9007199254740993" d="100" r="1"/><S d="100" k="3"/><S d="100" k="1"/></SegmentTimeline>
     </SegmentTemplate>
     <Representation id="v"/>
     <Representation id="other"><SegmentTemplate k="2"/></Representation>
    </AdaptationSet></Period></MPD>)";
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(xml, url, m, error)) << error;
    ASSERT_EQ(m.periods.front().tracks.size(), 2u);
    const auto &v = m.periods.front().tracks[0];
    EXPECT_EQ(v.runs->size(), 3u);
    const auto &other = m.periods.front().tracks[1];
    EXPECT_EQ(other.runs, v.runs);
    EXPECT_EQ(other.next(2 * second, 3 * second)->end_us, 2500000);
    auto part = v.next(2250000, 4 * second);
    ASSERT_TRUE(part);
    EXPECT_EQ(part->number, 7);
    EXPECT_EQ(part->sub_number, 1u);
    EXPECT_FALSE(part->independent);
    EXPECT_EQ(part->end_us, 2500000);
    EXPECT_EQ(v.segment(*part).url,
              "https://example.invalid/live/v/9007199254740993/0007-01-$.m4s");
    part = v.next(part->end_us, 4 * second);
    ASSERT_TRUE(part);
    EXPECT_TRUE(part->independent);
    EXPECT_EQ(part->parent_end_us, 3 * second);
    part = v.next(3 * second, 4 * second);
    ASSERT_TRUE(part);
    EXPECT_EQ(part->sub_number, 0u);
    EXPECT_EQ(v.segment(*part).url,
              "https://example.invalid/live/v/9007199254741093/0008-00-$.m4s");
    part = v.next(4 * second, 6 * second);
    for (unsigned n = 0; n < 3; ++n)
    {
        ASSERT_TRUE(part);
        EXPECT_EQ(part->parts, 3u);
        EXPECT_EQ(part->sub_number, n);
        EXPECT_EQ(part->end_us, 4 * second + (n + 1) * second / 3);
        part = v.next(part->end_us, 6 * second);
    }
    ASSERT_TRUE(part);
    EXPECT_EQ(part->parts, 1u);
    EXPECT_EQ(part->number, 10);
    EXPECT_EQ(part->end_us, 6 * second);
}

TEST(DashSubNumber, DurationAndClippingKeepOriginalSubNumbers)
{
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(Document(R"(<SegmentTemplate duration="6" timescale="1" k="4"
        startNumber="42" media="s-$Number$-$Time$-$SubNumber$.m4s"/>)",
                               R"(mediaPresentationDuration="PT8S")"),
                      url, m, error))
        << error;
    const auto &v = m.periods[0].tracks[0];
    auto ref = v.next(7500000, 8 * second);
    ASSERT_TRUE(ref);
    EXPECT_EQ(v.segment(*ref).url, "https://example.invalid/live/s-43-6-1.m4s");
    EXPECT_EQ(ref->end_us, 8 * second);
    EXPECT_FALSE(ref->independent);
    EXPECT_FALSE(v.next(8 * second, 9 * second));
    ASSERT_TRUE(
        Parse(Document(R"(<SegmentTemplate presentationTimeOffset="3" media="$Time$-$SubNumber$">
        <SegmentTimeline><S t="0" d="8" k="4" r="-1"/></SegmentTimeline></SegmentTemplate>)",
                       R"(mediaPresentationDuration="PT10S")"),
              url, m, error));
    ref = m.periods[0].tracks[0].next(0, second);
    ASSERT_TRUE(ref);
    EXPECT_EQ(ref->sub_number, 1u);
    EXPECT_EQ(ref->start_us, 0);
    EXPECT_EQ(ref->end_us, second);
    EXPECT_FALSE(ref->independent);
    const auto join = FindStart(m.periods[0].tracks[0], nullptr, 0, 10 * second, 0, 0);
    ASSERT_TRUE(join);
    EXPECT_EQ(join->position_us, 5 * second);
}

TEST(DashSubNumber, InvalidMetadataDoesNotAffectOrdinaryTemplates)
{
    Manifest m;
    std::string error;
    for (
        const auto *invalid :
        {R"(<SegmentTemplate media="$Number$-$SubNumber$" duration="2"/>)",
         R"(<SegmentTemplate media="$SubNumber$" k="0" duration="2"/>)",
         R"(<SegmentTemplate media="$SubNumber$" k="513" duration="2"/>)",
         R"(<SegmentTemplate media="$SubNumber%0999d$" k="4" duration="2"/>)",
         R"(<SegmentTemplate media="$Number$" k="4" initialization="$SubNumber$" duration="2"/>)",
         R"(<SegmentTemplate media="$SubNumber$"><SegmentTimeline><S d="2" k="-1"/></SegmentTimeline></SegmentTemplate>)"})
        EXPECT_FALSE(Parse(Document(invalid), url, m, error));
    ASSERT_TRUE(Parse(Document(R"(<SegmentTemplate media="$$SubNumber$$-$Number$">
        <SegmentTimeline><S d="2" k="4" r="1000000"/></SegmentTimeline></SegmentTemplate>)"),
                      url, m, error))
        << error;
    const auto &v = m.periods[0].tracks[0];
    ASSERT_EQ(v.runs->size(), 1u);
    const auto ref = v.next(0, second);
    ASSERT_TRUE(ref);
    EXPECT_EQ(ref->end_us, 2 * second);
    EXPECT_EQ(ref->parts, 0u);
    EXPECT_EQ(v.segment(*ref).url, "https://example.invalid/live/$SubNumber$-1");
}

TEST(DashChoices, QualityLimitsAndTrackIdentitySurviveReordering)
{
    const auto video = [](unsigned rate, unsigned width, std::string codec = "avc1.640028")
    {
        Track t;
        t.bandwidth = rate;
        t.width = width;
        t.height = width / 2;
        t.codec = std::move(codec);
        return t;
    };
    EXPECT_FALSE(Selection::supported(video(8000, 1600, "av01.0.05M.08")));
    EXPECT_FALSE(Selection::supported(video(8000, 1600, "avc1.6e0028")));
    EXPECT_FALSE(Selection::supported(video(8000, 4096)));
    Manifest manifest;
    auto &tracks = manifest.periods.emplace_back().tracks;
    tracks = {video(5000, 1600), video(8000, 2400), video(4000, 1600), video(5000, 1600)};
    Options o;
    o.quality = {5000, 1600, 800, IPTV_HLS_CODEC_AVC, IPTV_HLS_VIDEO_RANGE_UNKNOWN};
    Selection selection(o);
    auto menu = selection.choices(manifest, 0);
    ASSERT_EQ(menu->video.size(), 3u);
    ASSERT_LT(menu->selected, menu->video.size());
    EXPECT_TRUE(SameQuality(menu->video[menu->selected].quality, o.quality));
    tracks = {video(4500, 1920), video(6000, 1280), video(3000, 1280)};
    menu = selection.choices(manifest, 0);
    ASSERT_LT(menu->selected, menu->video.size());
    EXPECT_EQ(menu->video[menu->selected].quality.bandwidth, 3000u);
    selection.fail(*menu);
    EXPECT_EQ(menu->selected, IPTV_HLS_NO_VARIANT);
}

TEST(DashChoices, NeverReplaceAnActiveSegmentAtAnUnalignedBoundary)
{
    Manifest m;
    auto &p = m.periods.emplace_back();
    for (auto rate : {1000, 750, 500})
    {
        auto &t = p.tracks.emplace_back();
        t.bandwidth = rate;
        t.runs = std::make_shared<std::vector<iptv::dash::Run>>(
            1, iptv::dash::Run{0, rate == 750 ? 3 : 2, 10, 1});
    }
    Selection selection({});
    const auto menu = selection.choices(m, 0);
    EXPECT_FALSE(selection.fail(*menu, &p, second));
    EXPECT_EQ(menu->selected, 0u);
    ASSERT_TRUE(selection.fail(*menu, &p, 2 * second));
    EXPECT_EQ(menu->video[menu->selected].quality.bandwidth, 500u);
}

TEST(DashChoices, LanguagesRolesAndBitrateAlternativesFollowTheSelectedProgram)
{
    const auto xml = R"(<MPD mediaPresentationDuration="PT12S"><Period>
        <SegmentTemplate duration="2" media="$RepresentationID$-$Number$.m4s"/>
        <AdaptationSet contentType="audio" id="de" lang="de" codecs="mp4a.40.2">
          <Label>Deutsch</Label><Representation id="d1" bandwidth="64000"/>
          <Representation id="d2" bandwidth="128000"/></AdaptationSet>
        <AdaptationSet contentType="audio" id="ad" lang="de" codecs="mp4a.40.2">
          <Role value="description"/><Representation id="d3" bandwidth="192000"/></AdaptationSet>
        <AdaptationSet contentType="audio" id="us" lang="en-US" codecs="ac-3">
          <Role value="main"/><Representation id="e" bandwidth="96000"/></AdaptationSet>
        </Period></MPD>)";
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(xml, url, m, error)) << error;
    Selection selection({});
    auto menu = selection.choices(m, 0);
    ASSERT_EQ(menu->audio.size(), 3u);
    EXPECT_EQ(menu->audio[0].track.id, "d2");
    EXPECT_TRUE(menu->audio[1].track.description);
    EXPECT_EQ(menu->default_audio, menu->audio[2].pid);
    const auto german = menu->audio[0].pid;
    selection.choose(&menu->audio[0]);
    auto &tracks = m.periods[0].tracks;
    std::reverse(tracks.begin(), tracks.end());
    menu = selection.choices(m, 0);
    EXPECT_EQ(selection.preferred(*menu), german);
    for (auto &t : tracks)
        t.adaptation_id += "-ad";
    menu = selection.choices(m, 0);
    const auto *replacement = menu->find(selection.preferred(*menu));
    ASSERT_NE(replacement, nullptr);
    EXPECT_EQ(replacement->track.label, "Deutsch");
    EXPECT_FALSE(replacement->track.description);
    selection.choose(nullptr);
    EXPECT_EQ(selection.preferred(*menu), 0u);
}

TEST(DashReader, NamespaceInheritanceRawTicksAndSharedRepeats)
{
    constexpr auto xml = R"(<d:MPD xmlns:d="urn:mpeg:dash:schema:mpd:2011"
        xmlns:ext="urn:foreign" xml:base="root/" type="dynamic" minimumUpdatePeriod="PT0S"
        availabilityStartTime="1970-01-01T01:00:00.123456+01:00">
      <d:Location>../next.mpd</d:Location>
      <d:BaseURL availabilityTimeOffset="0.25">a/</d:BaseURL><d:BaseURL>b/</d:BaseURL>
      <d:Period start="PT3S"><d:AdaptationSet contentType="video" codecs="avc1.4d4028">
      <d:Representation id="good" bandwidth="1500"/>
      <d:Representation id="bad"><d:SegmentTemplate timescale="0"/></d:Representation>
      <d:Representation id="low" bandwidth="200"/>
      <d:SegmentTemplate timescale="1000" startNumber="8" presentationTimeOffset="9007199254740993"
        availabilityTimeComplete="false" availabilityTimeOffset="0.5"
        initialization="init-$RepresentationID$.mp4" media="$$-$Time$-$Number%05d$-$Bandwidth$.m4s">
        <d:SegmentTimeline><ext:S d="1"/><d:S t="9007199254740993" d="2000" r="9999999"/></d:SegmentTimeline>
      </d:SegmentTemplate></d:AdaptationSet></d:Period></d:MPD>)";
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(xml, url, m, error)) << error;
    EXPECT_EQ(m.availability_start_us, 123456);
    EXPECT_EQ(m.update_us, 0);
    ASSERT_EQ(m.locations.size(), 1u);
    EXPECT_EQ(m.locations.front(), "https://example.invalid/live/next.mpd");
    const auto &p = m.periods.front();
    ASSERT_EQ(p.tracks.size(), 2u);
    const auto &t = p.tracks.front();
    EXPECT_EQ(t.runs, p.tracks.back().runs);
    EXPECT_EQ(t.runs->size(), 1u);
    EXPECT_EQ(p.select(Kind::video, {}, 300)->id, "low");
    ASSERT_EQ(t.routes.size(), 2u);
    EXPECT_FALSE(t.routes[0].complete);
    EXPECT_EQ(t.routes[0].availability_offset_us, 750000);
    EXPECT_EQ(t.init(1).url, "https://example.invalid/live/root/b/init-good.mp4");
    const auto ref = t.next(5 * second, 7 * second);
    ASSERT_TRUE(ref);
    EXPECT_EQ(ref->start_us, 5 * second);
    EXPECT_EQ(t.segment(*ref).url,
              "https://example.invalid/live/root/a/$-9007199254742993-00009-1500.m4s");
    EXPECT_EQ(t.next(19999999LL * second, 20000002LL * second)->number, 10000006);
}

TEST(DashReader, ClippedRepeatStopsAtExplicitTickAndPeriodBoundary)
{
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(Document(R"(<SegmentTemplate media="$Time$"><SegmentTimeline>
    <S d="3" r="-1"/><S t="7" d="2" r="-1"/></SegmentTimeline></SegmentTemplate>)",
                               R"(mediaPresentationDuration="PT10.25S")"),
                      url, m, error))
        << error;
    const auto &t = m.periods[0].tracks[0];
    EXPECT_EQ(t.next(6 * second, 10 * second)->end_us, 7 * second);
    EXPECT_EQ(t.next(7 * second, 10 * second)->tick, 7);
    EXPECT_EQ(t.next(9 * second, 11 * second)->end_us, 10250000);
    EXPECT_FALSE(t.next(10250000, 11 * second));
}

TEST(DashReader, ManifestRefreshLocationAndLatencyUseTheirOwnScopes)
{
    Manifest m;
    std::string error;
    constexpr auto xml = R"(<MPD type="dynamic">
        <Location xml:base="../edge/">refresh.mpd</Location>
        <ServiceDescription><Latency target="4500" min="2000" max="6000"/>
        <PlaybackRate min="0.94" max="1.04"/></ServiceDescription>
        <ServiceDescription><Scope schemeIdUri="urn:unknown"/><Latency target="50"/></ServiceDescription>
        <Period><ServiceDescription><Latency target="3000"/></ServiceDescription>
        <AdaptationSet contentType="video"><Representation id="v">
        <SegmentTemplate timescale="1000" duration="4001" presentationTimeOffset="900"
          eptDelta="-500" media="$Number$_$Time$.m4s"/>
        </Representation></AdaptationSet></Period></MPD>)";
    ASSERT_TRUE(Parse(xml, url, m, error)) << error;
    ASSERT_EQ(m.locations.size(), 1u);
    EXPECT_EQ(m.locations[0], "https://example.invalid/edge/refresh.mpd");
    EXPECT_EQ(m.service.target_us, 4500000);
    EXPECT_EQ(m.service.max_rate, 1.04);
    EXPECT_EQ(m.periods[0].service.target_us, 3000000);
    const auto &track = m.periods[0].tracks[0];
    auto ref = track.next(0, 5 * second);
    ASSERT_TRUE(ref);
    EXPECT_EQ(ref->start_us, 0);
    EXPECT_EQ(ref->end_us, 3501000);
    EXPECT_EQ(track.segment(*ref).url, "https://example.invalid/live/1_900.m4s");
}

TEST(DashReader, RotatedPatternAndEndNumber)
{
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(Document(R"(<SegmentTemplate timescale="10" endNumber="4" media="$Time$">
    <SegmentTimeline><Pattern id="p"><P d="20" r="1"/><P d="30"/></Pattern>
    <S p="p" pE="4" r="12"/></SegmentTimeline></SegmentTemplate>)"),
                      url, m, error))
        << error;
    const auto &t = m.periods[0].tracks[0];
    EXPECT_EQ(t.next(0, second)->end_us, 2 * second);
    EXPECT_EQ(t.next(2 * second, 6 * second)->end_us, 5 * second);
    EXPECT_EQ(t.end(), 9 * second);
    EXPECT_FALSE(t.next(9 * second, 20 * second));
}

TEST(DashReader, RollingNumbersSurviveARefreshAndBadUpdatesAreAtomic)
{
    const auto xml = [](int first, int published)
    {
        return Document("<SegmentTemplate media=\"$Number$-$Time$\" startNumber=\"" +
                            std::to_string(first) + "\" duration=\"2\"/>",
                        "type=\"dynamic\" publishTime=\"2026-01-01T00:00:0" +
                            std::to_string(published) + "Z\"");
    };
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(xml(41, 1), url, m, error));
    ASSERT_TRUE(Parse(xml(43, 2), url, m, error, &m));
    EXPECT_FALSE(Parse(xml(41, 1), url, m, error, &m));
    EXPECT_FALSE(Parse("<!DOCTYPE MPD>" + xml(42, 3), url, m, error, &m));
    EXPECT_FALSE(
        Parse(Document(R"(<SegmentTemplate media="$Invalid$" duration="1"/>)"), url, m, error));
    EXPECT_FALSE(Parse(Document(R"(<SegmentTemplate media="$Time$"><SegmentTimeline>
      <S d="2" r="9223372036854775807"/></SegmentTimeline></SegmentTemplate>)"),
                       url, m, error));
    const auto &t = m.periods[0].tracks[0];
    EXPECT_FALSE(t.end());
    EXPECT_FALSE(m.update_us);
    const auto ref = t.next(0, 10 * second);
    ASSERT_TRUE(ref);
    EXPECT_EQ(ref->start_us, 4 * second);
    EXPECT_EQ(t.segment(*ref).url, "https://example.invalid/live/43-4");
}

TEST(DashReader, ExplicitListAndExactRanges)
{
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(Document(R"(<BaseURL>asset.mp4</BaseURL>
    <SegmentList duration="2"><Initialization range="0-99"/>
    <SegmentURL mediaRange="100-199"/><SegmentURL mediaRange="200-299"/></SegmentList>)"),
                      url, m, error));
    const auto &t = m.periods[0].tracks[0];
    EXPECT_EQ(t.init().range, (Range{0, 99}));
    const auto resource = t.segment(*t.next(2 * second, 4 * second));
    EXPECT_EQ(resource.url, "https://example.invalid/live/asset.mp4");
    EXPECT_EQ(resource.range, (Range{200, 299}));
    Time size;
    const auto headers = "Content-Range: bytes 200-299/300\r\nContent-Length: 100\r\n";
    EXPECT_TRUE(http::ParseStreamRange(headers, 206, 200, &size, 299));
    EXPECT_EQ(size, 300);
    EXPECT_FALSE(http::ParseStreamRange(headers, 206, 200, &size, 298));
    EXPECT_FALSE(http::ParseStreamRange("", 200, 0, &size, 99));
}

TEST(DashReader, IndexOffsetsStartAfterTheBoxAndInvalidIndexesAreAtomic)
{
    Manifest m;
    std::string error;
    ASSERT_TRUE(Parse(Document(R"(<BaseURL>file.mp4</BaseURL><SegmentBase indexRange="100-143"
      presentationTimeOffset="1"><Initialization range="0-99"/></SegmentBase>)"),
                      url, m, error));
    auto &t = m.periods[0].tracks[0];
    std::vector<std::uint8_t> index = {0, 0, 0, 44, 's', 'i', 'd', 'x', 0,  0,  0,    0, 0, 0, 0,
                                       1, 0, 0, 0,  10,  0,   0,   0,   10, 0,  0,    0, 6, 0, 0,
                                       0, 1, 0, 0,  0,   50,  0,   0,   0,  20, 0x90, 0, 0, 0};
    EXPECT_FALSE(t.attach_sidx(index, 199));
    ASSERT_TRUE(t.attach_sidx(index, 200));
    index[32] = 0x80;
    EXPECT_FALSE(t.attach_sidx(index, 200));
    const auto ref = t.next(0, second);
    ASSERT_TRUE(ref);
    EXPECT_TRUE(ref->independent);
    EXPECT_EQ(ref->end_us, 2 * second);
    EXPECT_EQ(t.segment(*ref).range, (Range{150, 199}));
}

Track Timed(Kind kind, Time first, Time duration = second)
{
    Track t;
    t.kind = kind;
    t.timescale = second;
    t.runs = std::make_shared<std::vector<Run>>(1, Run{first, duration, 100, 1});
    return t;
}

TEST(DashBuffer, EarlierReserveDoesNotUndoAudioAlignment)
{
    auto v = Timed(Kind::video, 0);
    auto a = Timed(Kind::audio, 20000);
    auto match = FindStart(v, &a, 0, 6100000, 4020000, 2750000);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->position_us, 3020000);
    EXPECT_EQ(match->audio->start_us, 3020000);
    EXPECT_EQ(match->video.start_us, 3000000);
    a = Timed(Kind::audio, 2020000);
    match = FindStart(v, &a, 0, 6100000, 0, 2250000);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->position_us, 2020000);
    EXPECT_EQ(match->video.start_us, 2000000);
}

TEST(DashBuffer, ALongerVideoIndexCannotSupplyMissingAudio)
{
    const auto v = Timed(Kind::video, 0);
    auto a = Timed(Kind::audio, 0);
    a.period_end_us = 5 * second;
    const auto match = FindStart(v, &a, 0, 9 * second, 4 * second, 2250000);
    ASSERT_TRUE(match);
    EXPECT_EQ(match->position_us, 2 * second);
}

TEST(DashBuffer, EstimateBurstsExcludeOutagesAndReserveAnExtraSegment)
{
    Cadence c;
    EXPECT_EQ(c.target(second, 0), 2250000);
    EXPECT_EQ(c.target(6 * second, 0), 6750000);
    Time at = 0;
    c.observe(at);
    for (Time interval : {6100000, 6200000, 6300000, 6100000, 30000000})
    {
        c.observe(at + 10000);
        at += interval;
        c.observe(at);
    }
    EXPECT_EQ(c.target(second, 0), 7050000);
    auto v = Timed(Kind::video, 0, 6 * second);
    const auto pair = FindStart(v, nullptr, 0, 24 * second, 22 * second, c.target(second, 0));
    ASSERT_TRUE(pair);
    EXPECT_EQ(pair->position_us, 12 * second);
}

TEST(DashBuffer, FuturePeriodsAndHolesNeverIncreasePlayableCoverage)
{
    std::deque<Batch> q(2);
    q[0].start_us = 2 * second;
    q[0].end_us = 2701000;
    q[1].period_us = q[1].start_us = q[0].end_us;
    q[1].end_us = 8 * second;
    EXPECT_EQ(Ready(q), 701000);
    q[1].period_us = 0;
    q[1].start_us = 3 * second;
    EXPECT_EQ(Ready(q), 701000);
    q[1].start_us = q[0].end_us;
    EXPECT_EQ(Ready(q), 6 * second);
}
} // namespace
} // namespace iptv::dash
