// ProsperoTV - Native DASH player and its buffer policy.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_dash.h"
#include "iptv_http.h"
#include "iptv_hls.h"
#include "iptv_stream.h"
#include "iptv_subtitles.h"

#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <tuple>

namespace iptv::dash
{
// The audio and video clocks can differ by one audio packet at a cut.
constexpr Time join_tolerance = 50000;
constexpr Time startup_us = 2250000;
constexpr Time max_ahead_us = 16 * second;

struct Start
{
    Segment video;
    std::optional<Segment> audio;
    Time position_us;
};

std::optional<Start> FindStart(const Track &video, const Track *audio, Time floor, Time edge,
                               Time desired, Time reserve);

class Cadence
{
  public:
    void observe(Time now);
    Time target(Time segment, Time update) const;

  private:
    std::array<Time, 20> gaps_{};
    Time last_ = -1;
    unsigned count_ = 0, next_ = 0;
};

struct Sample
{
    Time pts_us, dts_us, duration_us;
    std::vector<std::uint8_t> data;
    bool video, independent;
};

struct Fragment
{
    iptv_stream_format_t format{};
    std::deque<Sample> samples;
    Time start_us = 0, end_us = 0;
    std::size_t bytes = 0;
};

struct ChunkTiming
{
    Time first_dts = 0, next_dts = 0;
    unsigned packets = 0;
};

bool Extract(const Track &track, const Segment &ref, std::span<const std::uint8_t> init,
             std::span<const std::uint8_t> media, Fragment &out, std::string &error,
             ChunkTiming *timing = nullptr);

struct Options
{
    iptv_hls_quality_t quality{};
    std::uint64_t ceiling = UINT64_MAX;
    Time start_us = 0;
    bool automatic = false;
};

struct Video
{
    iptv_hls_quality_t quality;
    std::size_t index;
};

struct Audio
{
    std::uint32_t pid;
    Track track;
};

struct Caption
{
    SubtitleTrackInfo info;
    Track track;
};

// Menus follow the samples being submitted, even when the download worker
// has already reached another Period or a newer manifest.
struct Choices
{
    std::vector<Video> video;
    std::vector<Audio> audio;
    std::vector<Caption> captions;
    std::uint32_t selected = IPTV_HLS_NO_VARIANT, default_audio = 0;
    Time duration_us = 0;
    bool dynamic = false;

    const Audio *find(std::uint32_t pid) const;
};

class Selection
{
  public:
    explicit Selection(Options options) : options_(options)
    {
    }
    static bool supported(const Track &track);
    std::shared_ptr<Choices> choices(const Manifest &manifest, std::size_t period);
    bool fail(Choices &choices, const Period *playing = nullptr, Time position = 0);
    std::uint32_t preferred(const Choices &choices) const;
    void choose(const Audio *track);

  private:
    using Identity =
        std::tuple<std::string, std::string, std::string, std::string, unsigned, bool, bool, bool>;
    std::map<Identity, std::uint32_t> ids_;
    std::uint32_t next_pid_ = 2;
    using CaptionKey = std::tuple<std::string, std::string, bool, bool, unsigned>;
    std::map<CaptionKey, std::uint32_t> caption_ids_;
    std::uint32_t next_caption_ = 1;
    Options options_;
    std::optional<Audio> preference_;
    std::vector<iptv_hls_quality_t> failed_;
    bool eligible(const iptv_hls_quality_t &q) const;
    void select(Choices &choices) const;
    void addCaption(Choices &choices, const Track &track);
};

// Only validated media belongs here. The caller never counts a playlist
// reference or an in-flight request toward the reserve.
struct Batch
{
    iptv_stream_format_t format{};
    Time start_us = 0, end_us = 0, period_us = 0;
    std::size_t bytes = 0;
    std::deque<Sample> samples;
    std::shared_ptr<const Choices> choices;
    int audio_result = 0;
    std::uint64_t sequence = 0;
};

Time Ready(const std::deque<Batch> &queue);
bool TakePair(Fragment &video, Fragment *audio, Time period, Batch &batch, Time limit = INT64_MAX);

struct CaptionImage
{
    std::shared_ptr<const std::vector<std::uint8_t>> png;
    std::string url;
    unsigned canvas_width = 1920, canvas_height = 1080;
    unsigned x = 0, y = 0, width = 0, height = 0;
};

struct TextCue
{
    Time start_us, end_us;
    std::string text;
    std::shared_ptr<const CaptionImage> image{};
};
bool ExtractWebVtt(const Track &track, const Segment &ref, std::span<const std::uint8_t> init,
                   std::span<const std::uint8_t> media, std::vector<TextCue> &out);
bool ExtractTtml(const Track &track, const Segment &ref, std::span<const std::uint8_t> init,
                 std::span<const std::uint8_t> media, std::vector<TextCue> &out);
bool RenderImage(const CaptionImage &image, std::span<const std::uint8_t> bytes, SubtitleCue &cue);

bool Fetch(const http::RequestHeaders &headers, const std::atomic<bool> &stop,
           const Resource &resource, std::size_t cap, std::vector<std::uint8_t> &out,
           std::string *effective = nullptr, Time *size = nullptr, bool manifest = false);

class CaptionReader
{
  public:
    CaptionReader(const http::RequestHeaders &headers, Subtitles &output,
                  const std::atomic<Time> &position, std::uint32_t restore);
    ~CaptionReader();
    void offer(std::shared_ptr<const Choices> choices, Time period, Time first, Time end,
               bool reposition = false);

  private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

class History;
struct Sink
{
    void *context;
    bool (*stopped)(void *);
    bool (*submit)(void *, const iptv_stream_format_t &, const Sample &);
    void (*publish)(void *, const Choices &, std::uint32_t, int);
    std::uint32_t (*request)();
    Time (*position)(void *);
    void (*network)(void *, std::uint64_t, Time);
    void (*failed)(std::uint64_t);
    CaptionReader *captions;
    History *history;
    bool (*reposition)(void *, Time);
};
int Play(const char *url, const http::RequestHeaders &headers, const Sink &sink, std::string &error,
         const Options &options, std::string initial_manifest = {});
} // namespace iptv::dash
