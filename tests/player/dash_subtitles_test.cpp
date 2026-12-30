// ProsperoTV - WebVTT and TTML discovery, timing and subtitle controls on DASH.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include "player_test.h"

#include <filesystem>
#include <zlib.h>

namespace player_test
{
namespace
{
using namespace iptv::dash;
using iptv::player_subtitles;
using iptv::SubtitleError;

std::span<const std::uint8_t> Data(std::string_view text)
{
    return {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()};
}

// A self-contained fragmented text track. Two cues share the middle
// sample, followed by an explicit interval with no active cue.
std::string Words(std::initializer_list<std::uint32_t> values)
{
    std::string bytes;
    for (auto value : values)
        for (int shift = 24; shift >= 0; shift -= 8)
            bytes.push_back(static_cast<char>(value >> shift));
    return bytes;
}
std::string Box(const std::string &type, const std::string &payload)
{
    return Words({static_cast<std::uint32_t>(payload.size() + 8)}) + type + payload;
}
std::string Init(bool ttml = false)
{
    const auto entry =
        ttml ? Box("stpp", Words({0, 1}) + "http://www.w3.org/ns/ttml" + std::string(3, 0))
             : Box("wvtt", Words({0, 1}) + Box("vttC", "WEBVTT\n\n"));
    const auto table = Box("stbl", Box("stsd", Words({0, 1}) + entry) + Box("stts", Words({0, 0})) +
                                       Box("stsc", Words({0, 0})) + Box("stsz", Words({0, 0, 0})) +
                                       Box("stco", Words({0, 0})));
    const auto mdia = Box("mdia", Box("mdhd", Words({0, 0, 0, 1000, 0, 0})) +
                                      Box("hdlr", Words({0, 0}) + "text" + std::string(13, 0)) +
                                      Box("minf", Box("nmhd", Words({0})) + table));
    const auto track = Box("trak", Box("tkhd", Words({3, 0, 0, 1}) + std::string(68, 0)) + mdia);
    return Box("ftyp", "iso6" + Words({1}) + "iso6dash") +
           Box("moov", Box("mvhd", Words({0, 0, 0, 1000}) + std::string(84, 0)) + track +
                           Box("mvex", Box("trex", Words({0, 1, 1, 0, 0, 0}))));
}
std::string FragmentBytes(bool broken = false)
{
    const auto one = Box("vttc", Box("sttg", "align:center") + Box("payl", "First"));
    auto both = one + Box("vttc", Box("payl", "Second"));
    if (broken)
        both[0] = 0x7f;
    const auto moof = [&](unsigned offset)
    {
        return Box(
            "moof",
            Box("mfhd", Words({0, 1})) +
                Box("traf",
                    Box("tfhd", Words({0x20000, 1})) + Box("tfdt", Words({0, 8000})) +
                        Box("trun", Words({0x301, 3, offset, 500, static_cast<unsigned>(one.size()),
                                           1000, static_cast<unsigned>(both.size()), 500, 8}))));
    };
    return moof(moof(0).size() + 8) + Box("mdat", one + both + Box("vtte", ""));
}

std::string TtmlFragment(const std::vector<std::string> &samples, const std::string &png = {})
{
    std::string payload;
    std::string entries;
    for (const auto &sample : samples)
    {
        payload += sample + png;
        entries += Words({1000, static_cast<unsigned>(sample.size() + png.size())});
    }
    std::string subs;
    if (!png.empty())
        subs =
            Box("subs", Words({0x01000000, 1, 1}) + std::string("\0\2", 2) +
                            Words({static_cast<unsigned>(samples[0].size())}) + std::string(6, 0) +
                            Words({static_cast<unsigned>(png.size())}) + std::string(6, 0));
    const auto moof = [&](unsigned offset)
    {
        return Box(
            "moof",
            Box("mfhd", Words({0, 1})) +
                Box("traf",
                    Box("tfhd", Words({0x20000, 1})) + Box("tfdt", Words({0, 8000})) +
                        Box("trun", Words({0x301, static_cast<unsigned>(samples.size()), offset}) +
                                        entries) +
                        subs));
    };
    return moof(moof(0).size() + 8) + Box("mdat", payload);
}

constexpr auto ttmlHead = R"(<tt xmlns="http://www.w3.org/ns/ttml"
    xmlns:ttp="http://www.w3.org/ns/ttml#parameter"
    xmlns:tts="http://www.w3.org/ns/ttml#styling"
    xmlns:smpte="http://www.smpte-ra.org/schemas/2052-1/2010/smpte-tt")";
constexpr auto pixelPng = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+"
                          "KAAAADklEQVR4nGP4z8AAQg0AD3oDfnfpf5cAAAAASUVORK5CYII=";

std::string Paragraph(std::string_view text)
{
    return std::string(ttmlHead) + "><body><div>" + std::string(text) + "</div></body></tt>";
}

Track TtmlTrack(Kind kind = Kind::ttml)
{
    Track t;
    t.kind = kind;
    t.timescale = 1000;
    t.period_end_us = 6 * second;
    return t;
}

TEST(DashTtml, InheritedTimingWhitespaceAndTimedSpans)
{
    const auto xml =
        std::string(ttmlHead) + R"( ttp:profile="http://www.w3.org/ns/ttml/profile/imsc1/text">
        <head><styling><style xml:id="hidden" tts:display="none"/></styling></head>
        <body begin="1s"><div begin="500ms" dur="3s"><p begin="00:00:00.500" dur="4s">
            One   &amp; two<br/><span style="hidden">Invisible</span>Three<span begin="0.5s" end="1.5s"> four</span>
        </p></div></body></tt>)";
    std::vector<TextCue> cues;
    ASSERT_TRUE(ExtractTtml(TtmlTrack(), {1, 0, 0, 6 * second, true}, {}, Data(xml), cues));
    ASSERT_EQ(cues.size(), 3u);
    EXPECT_EQ(cues[0].start_us, 2 * second);
    EXPECT_EQ(cues[0].end_us, 2500000);
    EXPECT_EQ(cues[0].text, "One & two\nThree");
    EXPECT_EQ(cues[1].text, "One & two\nThree four");
    EXPECT_EQ(cues[2].start_us, 3500000);
    EXPECT_EQ(cues[2].end_us, 4500000);
}

TEST(DashTtml, FramesSubframesTicksAndSequentialTiming)
{
    const auto xml =
        std::string(ttmlHead) + R"( ttp:frameRate="30" ttp:frameRateMultiplier="1000 1001"
         ttp:subFrameRate="2" ttp:tickRate="90000"><body><div timeContainer="seq">
          <p begin="00:00:01:15.1" dur="30f">First</p>
          <p begin="9000t" dur="45000t" xml:space="preserve">  Spaced   out  </p>
          <p dur="0.01m">Third</p>
        </div></body></tt>)";
    std::vector<TextCue> cues;
    ASSERT_TRUE(ExtractTtml(TtmlTrack(), {1, 0, 0, 6 * second, true}, {}, Data(xml), cues));
    ASSERT_EQ(cues.size(), 3u);
    EXPECT_EQ(cues[0].start_us, 1517183);
    EXPECT_EQ(cues[0].end_us, 2518183);
    EXPECT_EQ(cues[1].start_us, 2618183);
    EXPECT_EQ(cues[1].end_us, 3118183);
    EXPECT_EQ(cues[1].text, "  Spaced   out  ");
    EXPECT_EQ(cues[2].start_us, 3118183);
    EXPECT_EQ(cues[2].end_us, 3718183);
}

TEST(DashTtml, PackedSamplesUseMediaOrLocalTimesAndClipToTheirOwnWindow)
{
    const auto one = Paragraph(R"(<p begin="8.125s" end="11s">Media</p>)");
    const auto two = Paragraph(R"(<p begin="250ms" dur="500ms">Local</p>)");
    auto track = TtmlTrack(Kind::mp4_ttml);
    track.period_start_us = 10 * second;
    track.period_end_us = 12 * second;
    track.presentation_offset = 8000;
    const Segment ref{1, 8000, 10 * second, 12 * second, true};
    std::vector<TextCue> cues;
    ASSERT_TRUE(ExtractTtml(track, ref, Data(Init(true)), Data(TtmlFragment({one, two})), cues));
    ASSERT_EQ(cues.size(), 2u);
    EXPECT_EQ(cues[0].start_us, 10125000);
    EXPECT_EQ(cues[0].end_us, 11000000);
    EXPECT_EQ(cues[1].start_us, 11250000);
    EXPECT_EQ(cues[1].end_us, 11750000);
    EXPECT_FALSE(ExtractTtml(track, ref, Data(Init()), Data(FragmentBytes()), cues));
    EXPECT_EQ(cues.size(), 2u);
}

TEST(DashTtml, CompressedDocumentsAreBoundedAndRequireACompleteStream)
{
    const auto compress = [](const std::string &text)
    {
        z_stream stream{};
        std::string compressed(compressBound(text.size()) + 32, '\0');
        EXPECT_EQ(deflateInit2(&stream, 1, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY),
                  Z_OK);
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(text.data()));
        stream.avail_in = text.size();
        stream.next_out = reinterpret_cast<Bytef *>(compressed.data());
        stream.avail_out = compressed.size();
        EXPECT_EQ(deflate(&stream, Z_FINISH), Z_STREAM_END);
        compressed.resize(stream.total_out);
        deflateEnd(&stream);
        return compressed;
    };
    std::vector<TextCue> cues;
    const auto track = TtmlTrack();
    const Segment ref{1, 0, 0, 6 * second, true};
    auto xml =
        compress(Paragraph(std::string(20000, ' ') + R"(<p begin="0s" end="1s">Compressed</p>)"));
    ASSERT_TRUE(ExtractTtml(track, ref, {}, Data(xml), cues));
    ASSERT_EQ(cues.size(), 1u);
    EXPECT_EQ(cues.front().text, "Compressed");
    xml.pop_back();
    EXPECT_FALSE(ExtractTtml(track, ref, {}, Data(xml), cues));
    const auto oversized = compress(Paragraph(std::string(2 * 1024 * 1024, ' ')));
    EXPECT_FALSE(ExtractTtml(track, ref, {}, Data(oversized), cues));
}

TEST(DashTtml, RejectsMalformedDocumentsWithoutPartialResults)
{
    auto track = TtmlTrack();
    const Segment ref{1, 0, 0, 6 * second, true};
    const auto valid = Paragraph("<p begin=\"1s\" dur=\"2s\">OK</p>");
    std::vector<TextCue> cues;
    ASSERT_TRUE(ExtractTtml(track, ref, {}, Data(valid), cues));
    for (const auto &bad : std::vector<std::string>{
             "<!DOCTYPE tt [<!ENTITY text 'hello'>]>" + valid, "<other><body/></other>",
             valid + "junk", "<tt xmlns=\"urn:unrelated\"><body><p>wrong</p></body></tt>",
             std::string(ttmlHead) + " ttp:tickRate=\"0\"><body/></tt>",
             Paragraph("<p begin=\"00:01:75\">Bad clock</p>"),
             Paragraph("<p begin=\"1s\">Valid</p><p begin=\"1.2.3s\">Bad</p>"),
             Paragraph("<p begin=\"999999999999999h\">Overflow</p>"),
             Paragraph("<p>" + std::string(9000, 'a') + "</p>")})
    {
        EXPECT_FALSE(ExtractTtml(track, ref, {}, Data(bad), cues));
        ASSERT_EQ(cues.size(), 1u);
        EXPECT_EQ(cues[0].text, "OK");
    }
    track.protected_content = true;
    EXPECT_FALSE(ExtractTtml(track, ref, {}, Data(valid), cues));
}

TEST(DashTtml, EmbeddedImageAndPackedPngSubsampleHaveIdenticalPixels)
{
    const auto xml = std::string(ttmlHead) + R"( tts:extent="100px 50px">
      <head><metadata><smpte:image xml:id="blue" imagetype="PNG" encoding="Base64">)" +
                     pixelPng + R"(</smpte:image></metadata><layout>
      <region xml:id="bottom" tts:origin="20% 80%" tts:extent="2px 1px"/></layout></head>
      <body><div begin="0s" dur="1s" region="bottom" smpte:backgroundImage="#blue"/></body></tt>)";
    std::vector<TextCue> cues;
    ASSERT_TRUE(ExtractTtml(TtmlTrack(), {1, 0, 0, second, true}, {}, Data(xml), cues));
    ASSERT_EQ(cues.size(), 1u);
    ASSERT_TRUE(cues.front().image && cues.front().image->png);
    const auto png = cues.front().image->png;
    iptv::SubtitleCue bitmap;
    ASSERT_TRUE(RenderImage(*cues[0].image, *png, bitmap));
    ASSERT_EQ(bitmap.bitmaps.size(), 1u);
    EXPECT_EQ(bitmap.canvas_width, 100u);
    EXPECT_EQ(bitmap.bitmaps[0].x, 20);
    EXPECT_EQ(bitmap.bitmaps[0].y, 40);
    EXPECT_EQ(bitmap.bitmaps[0].argb, (std::vector<std::uint32_t>{0xffff0000, 0x800000ff}));
    auto track = TtmlTrack(Kind::mp4_ttml);
    track.presentation_offset = 8000;
    const auto embedded = std::string(ttmlHead) + R"(><body><div dur="1s"
        smpte:backgroundImage="urn:mpeg:14496-30:subs:1"/></body></tt>)";
    const auto media = TtmlFragment({embedded}, std::string(png->begin(), png->end()));
    ASSERT_TRUE(
        ExtractTtml(track, {1, 8000, 0, second, true}, Data(Init(true)), Data(media), cues));
    ASSERT_EQ(cues.size(), 1u);
    ASSERT_TRUE(cues.front().image && cues.front().image->png);
    EXPECT_EQ(*cues.front().image->png, *png);
    EXPECT_FALSE(RenderImage(*cues.front().image, Data("missing"), bitmap));
}

TEST(DashWebVtt, FragmentClockAndSimultaneousCues)
{
    Track track;
    track.kind = Kind::mp4_webvtt;
    track.timescale = 90000;
    track.presentation_offset = 720000;
    track.period_start_us = 10 * second;
    track.period_end_us = 11250000;
    const Segment ref{1, 720000, 10 * second, 11250000, true};
    std::vector<TextCue> cues;
    ASSERT_TRUE(ExtractWebVtt(track, ref, Data(Init()), Data(FragmentBytes()), cues));
    ASSERT_EQ(cues.size(), 3u);
    EXPECT_EQ(cues[0].start_us, 10 * second);
    EXPECT_EQ(cues[0].end_us, 10500000);
    EXPECT_EQ(cues[1].start_us, 10500000);
    EXPECT_EQ(cues[2].start_us, 10500000);
    EXPECT_EQ(cues[2].end_us, 11250000);
    EXPECT_EQ(cues[2].text, "Second");
    EXPECT_FALSE(ExtractWebVtt(track, ref, Data(Init()), Data(FragmentBytes(true)), cues));
    EXPECT_EQ(cues.size(), 3u);
}

TEST(DashWebVtt, RawClocksAndTextStayOnTheVideoTimeline)
{
    Track t;
    t.kind = Kind::webvtt;
    t.period_start_us = 10 * second;
    t.timescale = 1000;
    t.presentation_offset = 8000;
    const Segment ref{2, 10000, 12 * second, 14 * second, true};
    std::vector<TextCue> cues;
    for (const auto &start : {"00:10.200", "00:02.200", "00:00.200"})
    {
        std::string end = start;
        end.replace(6, 3, "900");
        const auto data = std::string("\xef\xbb\xbfWEBVTT\r\n\r\nNOTE note\r\n\r\nid\r\n") + start +
                          " --> " + end + " line:90%\r\nFirst line\r\nSecond line\r\n";
        ASSERT_TRUE(ExtractWebVtt(t, ref, {}, Data(data), cues)) << start;
        ASSERT_EQ(cues.size(), 1u);
        EXPECT_EQ(cues[0].start_us, 12200000);
        EXPECT_EQ(cues[0].end_us, 12900000);
        EXPECT_NE(cues[0].text.find("Second line"), std::string::npos);
    }
    EXPECT_FALSE(ExtractWebVtt(t, ref, {}, Data("<html>missing</html>"), cues));
    t.protected_content = true;
    EXPECT_FALSE(ExtractWebVtt(t, ref, {}, Data("WEBVTT\n\n"), cues));
}

class DashCaptions : public PlayerTest
{
  protected:
    void serve(const std::string &name, const std::string &body)
    {
        Reply r;
        r.body = std::make_shared<const std::string>(body);
        server.on(name, r);
    }
    std::string manifest(const std::string &tracks)
    {
        for (const auto &file :
             std::filesystem::directory_iterator("build/player-tests/fixtures/dash"))
            if (file.path().extension() == ".m4s")
            {
                const auto name = file.path().filename().string();
                serve("/" + name, *Fixture("dash/" + name));
            }
        auto xml = *Fixture("dash/index.mpd");
        xml.insert(xml.find("</Period>"), tracks);
        return xml;
    }
    void start(const std::string &tracks)
    {
        serve("/text.mpd", manifest(tracks));
        const auto url = server.url("/text.mpd");
        Options options;
        options.authorization = "test-channel";
        Play(url, options);
    }
    bool active(Time at, std::size_t count)
    {
        return Until([&] { return !Running() || player_subtitles().at(at).size() == count; }, 4) &&
               Running();
    }
    static constexpr auto raw =
        R"(<AdaptationSet contentType="text" mimeType="text/vtt" lang="en-US">
        <Role value="caption"/><Label>English CC</Label>
        <Representation id="en"><BaseURL>english.vtt</BaseURL></Representation></AdaptationSet>)";
    static constexpr auto mp4 = R"(<AdaptationSet contentType="text" lang="fr">
        <Role value="forced-subtitle"/><Representation id="fr" mimeType="application/mp4" codecs="wvtt">
        <SegmentTemplate timescale="1000" presentationTimeOffset="8000" media="sub-$Time$.m4s" initialization="textinit.mp4">
        <SegmentTimeline><S t="8000" d="2000"/></SegmentTimeline></SegmentTemplate>
        </Representation></AdaptationSet>)";
};

TEST_F(DashCaptions, DashTimeshiftRewindsTheSelectedTtmlTimeline)
{
    serve("/text.mpd", manifest(R"(<AdaptationSet mimeType="application/ttml+xml" lang="fr">
        <Representation id="f"><BaseURL>french.ttml</BaseURL></Representation></AdaptationSet>)"));
    serve("/french.ttml", Paragraph(R"(<p begin="0s" end="2s">Earlier</p>
                                          <p begin="2s" end="6s">Later</p>)"));
    Options options;
    options.live = true;
    Play(server.url("/text.mpd"), options);
    ASSERT_TRUE(WaitForPictures(5));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks.front().id));
    ASSERT_TRUE(active(500000, 1));
    ASSERT_TRUE(WaitForPictures(56));
    ASSERT_TRUE(active(2400000, 1));
    EXPECT_EQ(subs.at(2400000).front()->text, "Later");
    ASSERT_TRUE(FirstAfter([] { EXPECT_EQ(iptv_player_seek_live(-30), 0); }));
    ASSERT_TRUE(active(500000, 1));
    EXPECT_EQ(subs.at(500000).front()->text, "Earlier");
    EXPECT_EQ(subs.state().selected, state.tracks.front().id);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashCaptions, SwitchBetweenStandaloneImscPackedTtmlAndWebVtt)
{
    serve("/english.vtt", "WEBVTT\n\n00:00.000 --> 00:05.000\nEnglish\n");
    serve("/french.ttml", Paragraph(R"(<p begin="0s" end="5s">A &amp; B<br/>&lt;literal&gt;</p>)"));
    serve("/tt-init.mp4", Init(true));
    const auto cue = Paragraph(R"(<p begin="0s" dur="1s">Deutsch</p>)");
    serve("/cc-8000.m4s", TtmlFragment({cue, cue}));
    start(std::string(raw) + R"(<AdaptationSet mimeType="application/ttml+xml" lang="fr">
       <Label>Français</Label><Role value="forced-subtitle"/>
       <Representation id="f"><BaseURL>french.ttml</BaseURL></Representation></AdaptationSet>
       <AdaptationSet contentType="text" lang="de"><Accessibility schemeIdUri="urn:tva:metadata:cs:AudioPurposeCS:2007" value="2"/>
       <Representation id="d" mimeType="application/mp4" codecs="stpp.ttml.im1t">
       <SegmentTemplate timescale="1000" presentationTimeOffset="8000" initialization="tt-init.mp4" media="cc-$Time$.m4s">
       <SegmentTimeline><S t="8000" d="2000"/></SegmentTimeline></SegmentTemplate></Representation>
       </AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(3));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 3u);
    EXPECT_EQ(state.selected, 0u);
    EXPECT_EQ(state.tracks[1].title, "Français");
    EXPECT_TRUE(state.tracks[1].forced);
    EXPECT_TRUE(state.tracks[2].hearing_impaired);
    EXPECT_EQ(state.tracks[2].codec, iptv::SubtitleCodec::ttml);
    EXPECT_TRUE(server.Requests("/french.ttml").empty());
    EXPECT_TRUE(server.Requests("/tt-init.mp4").empty());
    ASSERT_TRUE(subs.select(state.tracks[1].id));
    ASSERT_TRUE(active(600000, 1));
    EXPECT_EQ(subs.at(600000).front()->text, "A & B\n<literal>");
    EXPECT_TRUE(server.Requests("/tt-init.mp4").empty());
    ASSERT_TRUE(subs.select(state.tracks[2].id));
    ASSERT_TRUE(active(1200000, 1));
    EXPECT_EQ(subs.at(1200000).front()->text, "Deutsch");
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(active(1800000, 1));
    EXPECT_EQ(subs.at(1800000).front()->text, "English");
    EXPECT_TRUE(subs.select(0));
    EXPECT_TRUE(subs.at(2 * second).empty());
    EXPECT_EQ(Stop(), 1);
    EXPECT_EQ(server.Requests("/tt-init.mp4").size(), 1u);
    EXPECT_EQ(server.Requests("/cc-8000.m4s").size(), 1u);
    for (const auto &request : server.Requests())
        EXPECT_EQ(request.authorization, "test-channel");
}

TEST_F(DashCaptions, BadXmlCannotBlockTheNextSegmentOrPlayback)
{
    serve("/sub1.xml", "<!DOCTYPE tt><tt><body><p>Skipped</p></body></tt>");
    serve("/sub2.xml", Paragraph(R"(<p begin="100ms" dur="1200ms">Next</p>)"));
    serve("/sub3.xml", Paragraph(""));
    start(R"(<AdaptationSet contentType="text" mimeType="application/ttml+xml" lang="es">
      <SegmentTemplate duration="2" endNumber="3" media="sub$Number$.xml"/>
      <Representation id="es"/></AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(4));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks.front().id));
    ASSERT_TRUE(active(2300000, 1));
    EXPECT_EQ(subs.at(2300000).front()->text, "Next");
    EXPECT_EQ(subs.at(2300000).front()->start_us, 2100000);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_GE(console::Units().size(), 150u);
    EXPECT_GT(console::Sounds().size(), 260u);
    EXPECT_EQ(server.Requests("/sub1.xml").size(), 1u);
}

TEST_F(DashCaptions, LiveTtmlSelectionReturnsAfterAnUncaptionedBreak)
{
    const auto xml = manifest("");
    const auto start = xml.find("<AdaptationSet");
    const auto av = xml.substr(start, xml.find("</Period>") - start);
    const auto track = [](const std::string &id)
    {
        return R"(<AdaptationSet lang="es" mimeType="application/ttml+xml"><Label>Español</Label>
         <Representation id=")" +
               id + R"("><BaseURL>)" + id + ".xml</BaseURL></Representation></AdaptationSet>";
    };
    const auto head = "<Period duration=\"PT3S\">" + av + track("first") + "</Period>";
    const auto live = R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)" + head + "</MPD>";
    const auto final = "<MPD>" + head + "<Period duration=\"PT1S\">" + av +
                       "</Period><Period duration=\"PT3S\">" + av + track("return") +
                       "</Period></MPD>";
    server.on("/live.mpd",
              [live, final](const Request &request)
              {
                  Reply reply;
                  reply.body =
                      std::make_shared<const std::string>(request.count == 1 ? live : final);
                  return reply;
              });
    serve("/first.xml", Paragraph(R"(<p begin="0s" end="9s">First</p>)"));
    serve("/return.xml", Paragraph(R"(<p begin="0s" end="3s">Back</p>)"));
    Options options;
    options.live = true;
    Play(server.url("/live.mpd"), options);
    ASSERT_TRUE(WaitForPictures(5));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(active(500000, 1));
    EXPECT_EQ(subs.at(500000).front()->end_us, 3 * second);
    ASSERT_TRUE(Until(
        [&] { return console::LastPicture().pts_us >= 3100000 && subs.state().tracks.empty(); },
        3));
    EXPECT_TRUE(subs.at(3500000).empty());
    ASSERT_TRUE(active(4500000, 1));
    EXPECT_EQ(subs.at(4500000).front()->text, "Back");
    EXPECT_EQ(subs.state().selected, state.tracks[0].id);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
}

TEST_F(DashCaptions, LiveRefreshCanChangeTheSubtitleFormatInTheSamePeriod)
{
    auto live = manifest(raw);
    const auto type = live.find("type=\"static\"");
    ASSERT_NE(type, std::string::npos);
    live.replace(type, 13, R"(type="dynamic" minimumUpdatePeriod="PT1.5S")");
    live.insert(live.find("<Period ") + 8, R"(duration="PT3S" )");
    const auto updated = manifest(R"(<AdaptationSet mimeType="application/ttml+xml" lang="en-US">
        <Role value="caption"/><Label>English CC</Label>
        <Representation id="new"><BaseURL>switch.xml</BaseURL></Representation></AdaptationSet>)");
    server.on("/refresh.mpd",
              [live, updated](const Request &request)
              {
                  Reply reply;
                  reply.body =
                      std::make_shared<const std::string>(request.count == 1 ? live : updated);
                  return reply;
              });
    serve("/english.vtt", "WEBVTT\n\n00:00.000 --> 00:03.000\nBefore\n");
    serve("/switch.xml", Paragraph(R"(<p begin="3s" dur="2s">After</p>)"));
    Options options;
    options.live = true;
    Play(server.url("/refresh.mpd"), options);
    ASSERT_TRUE(WaitForPictures(3)) << iptv_player_last_error();
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks.front().id));
    ASSERT_TRUE(active(500000, 1));
    EXPECT_EQ(subs.at(500000).front()->text, "Before");
    ASSERT_TRUE(active(4 * second, 1));
    EXPECT_EQ(subs.at(4 * second).front()->text, "After");
    EXPECT_EQ(subs.state().selected, state.tracks.front().id);
    EXPECT_EQ(Stop(), 1);
}

TEST_F(DashCaptions, ImageReferenceCannotOpenADifferentOrigin)
{
    StreamServer other;
    serve("/text.ttml", std::string(ttmlHead) + "><body><div dur=\"5s\"><image src=\"" +
                            other.url("/unexpected.png") + "\"/></div></body></tt>");
    start(R"(<AdaptationSet mimeType="application/ttml+xml" lang="en">
        <Representation id="en"><BaseURL>text.ttml</BaseURL></Representation></AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(4));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks.front().id));
    ASSERT_TRUE(Until([&] { return subs.state().error == SubtitleError::unavailable; }, 3));
    EXPECT_TRUE(other.Requests().empty());
    EXPECT_TRUE(WaitForPictures(12));
    Stop();
}

TEST_F(DashCaptions, ImscImageUsesTheDocumentBaseAndExistingBitmapQueue)
{
    const auto source = std::string(ttmlHead) +
                        R"(><body><div dur="4s" smpte:backgroundImage="data:image/png;base64,)" +
                        pixelPng + R"("/></body></tt>)";
    std::vector<TextCue> data;
    ASSERT_TRUE(ExtractTtml(TtmlTrack(), {1, 0, 0, 6 * second, true}, {}, Data(source), data));
    ASSERT_EQ(data.size(), 1u);
    ASSERT_TRUE(data[0].image && data[0].image->png);
    const auto bytes = data[0].image->png;
    Reply redirect;
    redirect.status = 302;
    redirect.location = "/assets/subtitles.xml";
    server.on("/image.xml", redirect);
    serve("/assets/subtitles.xml", std::string(ttmlHead) + R"( tts:extent="1280px 720px">
        <head><layout><region xml:id="line" tts:origin="100px 500px" tts:extent="2px 1px"/></layout></head>
        <body><div begin="0s" end="5s" region="line"><image src="picture.png" type="image/png"/></div></body></tt>)");
    serve("/assets/picture.png", std::string(bytes->begin(), bytes->end()));
    start(R"(<AdaptationSet mimeType="application/ttml+xml" lang="it">
      <Representation id="i"><BaseURL>image.xml</BaseURL></Representation></AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(4));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    EXPECT_TRUE(server.Requests("/assets/picture.png").empty());
    ASSERT_TRUE(subs.select(state.tracks.front().id));
    ASSERT_TRUE(active(2 * second, 1));
    auto cue = subs.at(2 * second).front();
    EXPECT_EQ(cue->canvas_width, 1280u);
    ASSERT_EQ(cue->bitmaps.size(), 1u);
    EXPECT_EQ(cue->bitmaps[0].x, 100);
    EXPECT_EQ(cue->bitmaps[0].y, 500);
    EXPECT_EQ(cue->bitmaps[0].argb, (std::vector<std::uint32_t>{0xffff0000, 0x800000ff}));
    EXPECT_TRUE(subs.select(0));
    EXPECT_TRUE(subs.at(2 * second).empty());
    EXPECT_EQ(Stop(), 1);
    const auto images = server.Requests("/assets/picture.png");
    ASSERT_EQ(images.size(), 1u);
    EXPECT_EQ(images[0].authorization, "test-channel");
}

TEST_F(DashCaptions, OffLanguageSelectionAndPackedWebVttUseTheSharedMenu)
{
    serve("/english.vtt", "WEBVTT\n\n00:00.000 --> 00:05.000\nHello <i>world</i>\n");
    serve("/textinit.mp4", Init());
    serve("/sub-8000.m4s", FragmentBytes());
    start(std::string(raw) + mp4 +
          R"(<AdaptationSet contentType="text" mimeType="application/mp4" codecs="stpp">
        <Representation id="ttml"><SegmentTemplate duration="1" media="unused-$Number$"/></Representation></AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(3)) << iptv_player_last_error();
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 3u);
    EXPECT_EQ(state.tracks[2].codec, iptv::SubtitleCodec::ttml);
    EXPECT_EQ(state.selected, 0u);
    EXPECT_TRUE(server.Requests("/english.vtt").empty());
    EXPECT_TRUE(server.Requests("/textinit.mp4").empty());
    EXPECT_EQ(state.tracks[0].title, "English CC");
    EXPECT_EQ(state.tracks[0].language, "en-us");
    EXPECT_TRUE(state.tracks[0].hearing_impaired);
    EXPECT_TRUE(state.tracks[1].forced);
    EXPECT_EQ(state.tracks[1].language, "fr");
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(active(300000, 1));
    EXPECT_EQ(subs.at(300000).front()->text, "Hello world");
    EXPECT_TRUE(server.Requests("/textinit.mp4").empty());
    ASSERT_TRUE(subs.select(state.tracks[1].id));
    ASSERT_TRUE(active(900000, 2));
    EXPECT_EQ(subs.at(900000)[1]->text, "Second");
    EXPECT_TRUE(subs.at(1500000).empty());
    EXPECT_TRUE(subs.select(0));
    EXPECT_TRUE(subs.at(1600000).empty());
    EXPECT_EQ(Stop(), 1);
    EXPECT_TRUE(subs.state().tracks.empty());
    for (const auto &request : server.Requests())
    {
        EXPECT_FALSE(request.path.starts_with("/unused-"));
        EXPECT_EQ(request.authorization, "test-channel");
    }
}

TEST_F(DashCaptions, BrokenSegmentCannotStopPlaybackOrTheFollowingCaption)
{
    serve("/text-1.vtt", "missing");
    serve("/text-2.vtt", "WEBVTT\n\n00:00.000 --> 00:01.500\nLater\n");
    serve("/text-3.vtt", "WEBVTT\n\n");
    start(R"(<AdaptationSet contentType="text" lang="es" mimeType="text/vtt">
        <SegmentTemplate duration="2" endNumber="3" media="text-$Number$.vtt"/>
        <Representation id="es"/></AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(3));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks.front().id));
    ASSERT_TRUE(active(2100000, 1));
    EXPECT_EQ(subs.at(2100000)[0]->text, "Later");
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
    EXPECT_GE(console::Units().size(), 150u);
    EXPECT_GT(console::Sounds().size(), 260u);
    EXPECT_EQ(server.Requests("/text-1.vtt").size(), 1u);
}

TEST_F(DashCaptions, StalledTextServerDoesNotBlockPicturesOrLeaving)
{
    Reply r;
    r.silent = true;
    server.on("/english.vtt", r);
    start(raw);
    ASSERT_TRUE(WaitForPictures(4));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(Until([&] { return !server.Requests("/english.vtt").empty(); }));
    EXPECT_TRUE(WaitForPictures(25));
    const auto at = console::Now();
    EXPECT_EQ(Stop(), 1);
    EXPECT_LT(console::Now() - at, kPromptly);
}

TEST_F(DashCaptions, TrackRestoresOnSeek)
{
    std::string text = "WEBVTT\n\n00:00.000 --> 00:02.500\nBefore\n\n"
                       "00:03.000 --> 00:05.900\nAfter\n\n";
    serve("/english.vtt", text);
    start(raw);
    ASSERT_TRUE(WaitForPictures(6));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(active(500000, 1));
    ASSERT_EQ(Seek(3 * second), IPTV_STREAM_OK);
    ASSERT_TRUE(
        Until([&] { return server.Requests("/english.vtt").size() >= 2 || !Running(); }, 3));
    ASSERT_TRUE(active(3500000, 1)) << iptv_player_last_error();
    EXPECT_EQ(subs.at(3500000)[0]->text, "After");
    EXPECT_EQ(subs.state().selected, state.tracks[0].id);
    Stop();
}

TEST_F(DashCaptions, ChangingTracksCancelsAStallAndScopesRangeRequests)
{
    Reply silent;
    silent.silent = true;
    server.on("/english.vtt", silent);
    StreamServer other;
    const std::string vtt = "WEBVTT\n\n00:00.000 --> 00:06.000\nOther language\n";
    Reply reply;
    reply.body = std::make_shared<const std::string>("head" + vtt + "tail");
    other.on("/captions", reply);
    start(std::string(raw) + R"(<AdaptationSet lang="it" mimeType="text/vtt">
        <Representation id="it"><BaseURL>)" +
          other.url("/captions") +
          R"(</BaseURL><SegmentList duration="6"><SegmentURL mediaRange="4-)" +
          std::to_string(3 + vtt.size()) + R"("/></SegmentList></Representation></AdaptationSet>)");
    ASSERT_TRUE(WaitForPictures(4));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 2u);
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(Until([&] { return !server.Requests("/english.vtt").empty(); }, 3));
    const auto at = console::Now();
    ASSERT_TRUE(subs.select(state.tracks[1].id));
    ASSERT_TRUE(active(2 * second, 1));
    EXPECT_LT(console::Now() - at, kPromptly);
    EXPECT_EQ(subs.at(2 * second)[0]->text, "Other language");
    EXPECT_EQ(subs.state().error, SubtitleError::none);
    const auto requests = other.Requests();
    ASSERT_EQ(requests.size(), 1u);
    EXPECT_TRUE(requests.front().authorization.empty());
    EXPECT_EQ(requests.front().offset, 4);
    EXPECT_EQ(requests.front().end, static_cast<std::int64_t>(3 + vtt.size()));
    Stop();
}

TEST_F(DashCaptions, MissingTextReportsAnErrorAndCanBeRetried)
{
    Reply unavailable;
    unavailable.status = 404;
    server.on("/english.vtt", unavailable);
    start(raw);
    ASSERT_TRUE(WaitForPictures(3));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    const auto id = state.tracks[0].id;
    ASSERT_TRUE(subs.select(id));
    ASSERT_TRUE(Until([&] { return subs.state().error == SubtitleError::unavailable; }, 3));
    serve("/english.vtt", "WEBVTT\n\n00:00.000 --> 00:06.000\nRecovered\n");
    ASSERT_TRUE(subs.select(id));
    ASSERT_TRUE(active(2 * second, 1));
    EXPECT_EQ(subs.at(2 * second).front()->text, "Recovered");
    EXPECT_EQ(subs.state().error, SubtitleError::none);
    EXPECT_TRUE(WaitForPictures(10));
    Stop();
}

TEST_F(DashCaptions, APeriodWithoutTextClearsCuesAndThenRestoresTheLanguage)
{
    const auto xml = manifest("");
    const auto first = xml.find("<AdaptationSet");
    const auto media = xml.substr(first, xml.find("</Period>") - first);
    const auto head = "<Period duration=\"PT3S\">" + media + raw + "</Period>";
    auto returning = std::string(raw);
    returning.replace(returning.find("id=\"en\""), 7, "id=\"later\"");
    returning.replace(returning.find("english.vtt"), 11, "next.vtt");
    const auto live = R"(<MPD type="dynamic" minimumUpdatePeriod="PT0.25S">)" + head + "</MPD>";
    const auto final = "<MPD>" + head + "<Period duration=\"PT1S\">" + media +
                       "</Period><Period duration=\"PT3S\">" + media + returning +
                       "</Period></MPD>";
    server.on("/change.mpd",
              [live, final](const Request &r)
              {
                  Reply response;
                  response.body = std::make_shared<const std::string>(r.count == 1 ? live : final);
                  return response;
              });
    serve("/english.vtt", "WEBVTT\n\n00:00.000 --> 00:08.000\nFirst\n");
    serve("/next.vtt", "WEBVTT\n\n00:00.000 --> 00:03.000\nNext\n");
    Options options;
    options.live = true;
    Play(server.url("/change.mpd"), options);
    ASSERT_TRUE(WaitForPictures(5));
    auto &subs = player_subtitles();
    const auto state = subs.state();
    ASSERT_EQ(state.tracks.size(), 1u);
    ASSERT_TRUE(subs.select(state.tracks[0].id));
    ASSERT_TRUE(active(500000, 1));
    EXPECT_EQ(subs.at(500000)[0]->end_us, 3 * second);
    ASSERT_TRUE(Until(
        [&] { return console::LastPicture().pts_us >= 3100000 && subs.state().tracks.empty(); },
        3));
    EXPECT_TRUE(subs.at(3500000).empty());
    ASSERT_TRUE(active(4500000, 1));
    EXPECT_EQ(subs.at(4500000)[0]->text, "Next");
    EXPECT_EQ(subs.state().selected, state.tracks[0].id);
    EXPECT_EQ(Wait(), 0) << iptv_player_last_error();
}
} // namespace
} // namespace player_test
