// ProsperoTV - Incremental CMAF media in one or more DASH responses.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "iptv_dash_player.h"

namespace iptv::dash
{
// A byte read may end anywhere, including midway through an extended box
// header. Keep the validated prefix so a replacement GET can be checked
// byte for byte without resubmitting any of it.
class ChunkFramer
{
  public:
    using Bytes = std::span<const std::uint8_t>;
    static constexpr std::size_t max_bytes = 32u * 1024 * 1024;
    enum class State
    {
        need_input,
        ready,
        invalid
    };
    bool feed(Bytes bytes);
    State next(Bytes &chunk);
    void commit();
    void restart();
    bool finished() const;

  private:
    std::vector<std::uint8_t> bytes_;
    std::size_t parsed_ = 0, start_ = 0, committed_ = 0, replay_ = 0;
    unsigned boxes_ = 0, committed_boxes_ = 0, pairs_ = 0;
    bool movie_ = false, pending_ = false, bad_ = false;
};

bool Available(const Route &route, const Segment &ref, Time now);
Time AvailabilityWait(const Route &route, const Segment &ref, Time now);
bool Available(const Track &track, const Segment &ref, Time now);

// A successor is eligible only within the same parent on the current route.
std::string FollowingPart(const Track &track, const Segment &ref, std::size_t route, Time now);

// One response per track feeds the decoder. Numbered parts share the parent's decode
// clock and reorder queue, but each URL has its own HTTP retry history.
class ChunkReader
{
  public:
    enum class Result
    {
        media,
        next_part,
        done,
        retry,
        invalid,
        lost
    };
    ChunkReader(const Track &track, const Segment &ref, std::size_t route,
                const http::RequestHeaders &headers, bool require_keyframe, bool live_tail);
    ~ChunkReader();
    ChunkReader(const ChunkReader &) = delete;
    ChunkReader &operator=(const ChunkReader &) = delete;
    Time wait(Time now) const;
    bool open(Time now, bool dynamic);
    Result read(const std::atomic<bool> &stop, Time now, bool dynamic, ChunkFramer::Bytes init,
                Fragment &out, std::string &error);
    Time end() const
    {
        return ref_.end_us;
    }
    Time start() const
    {
        return ref_.start_us;
    }
    bool committed() const
    {
        return advanced_ || shown_until_.has_value();
    }
    std::size_t transferred = 0;
    Time elapsed = 0;

  private:
    Track track_;
    Segment ref_;
    std::size_t route_;
    std::string url_;
    bool need_key_, paced_ = false, advanced_ = false;
    http::RequestHeaders headers_;
    http::SegmentReader reader_{&headers_};
    http::StreamRequest request_{};
    ChunkFramer framer_;
    unsigned retries_ = 0;
    Time network_us_ = 0;
    std::size_t received_ = 0;
    std::optional<Time> next_dts_, shown_until_;
    Fragment pending_;
    Result interrupted(std::string &error);
    Result invalid(std::string &error);
    Result finish(std::string &error);
    bool decode(ChunkFramer::Bytes init, ChunkFramer::Bytes chunk, Fragment &out,
                std::string &error);
};
} // namespace iptv::dash
