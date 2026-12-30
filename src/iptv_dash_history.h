// ProsperoTV - Session-local DVR for direct DASH samples.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_dash_player.h"
#include "iptv_timeshift.h"

namespace iptv::dash
{
// The sample queue serializes append, seek and read. Controls can inspect a
// small snapshot without waiting for a segment copy or touching that queue.
class History
{
  public:
    struct Window
    {
        Time first = -1, end = -1;
    };
    struct Position
    {
        std::uint64_t sequence;
        std::size_t sample;
        Time pts;
    };
    explicit History(std::size_t capacity = Timeshift::max_bytes,
                     Time duration = Timeshift::max_duration_us);
    ~History();
    History(const History &) = delete;
    History &operator=(const History &) = delete;
    bool available() const
    {
        return storage_ != nullptr;
    }
    Window window() const;
    void append(Batch &batch);
    std::optional<Position> seek(Time target) const;
    bool read(std::uint64_t sequence, Batch &out, const Position *start = nullptr) const;
    std::uint64_t next() const
    {
        return next_;
    }
    std::uint64_t oldest() const
    {
        return next_ - records_.size();
    }

    // Only the foreground player and its decoder poll callback use these.
    std::optional<Time> request;
    bool paused = false;
    bool expired = false;

  private:
    struct Packet
    {
        Time pts, dts, duration;
        std::size_t bytes;
        bool video, key;
    };
    struct Record
    {
        std::uint64_t offset;
        Time start, end, period;
        iptv_stream_format_t format;
        std::shared_ptr<const Choices> choices;
        std::vector<Packet> packets;
        std::size_t menu_bytes = 0;
    };
    std::size_t capacity_;
    Time duration_;
    std::uint8_t *storage_;
    std::uint64_t tail_ = 0, next_ = 1;
    std::size_t index_bytes_ = 0;
    std::deque<Record> records_;
    std::deque<Position> keys_;
    mutable std::mutex mutex_;
    Window window_;
};
} // namespace iptv::dash
