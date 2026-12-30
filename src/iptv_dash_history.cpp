// ProsperoTV - Retain complete compressed DASH samples and random access points.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_history.h"
#include <algorithm>
#include <cstring>
#include <utility>

namespace iptv::dash
{
namespace
{
// A sliding MPD can replace the SegmentList or timeline every refresh.
// Budget the retained snapshots separately from the anonymous media ring.
constexpr std::size_t max_metadata = 32 * 1024 * 1024;
std::size_t TrackBytes(const Track &t)
{
    std::size_t bytes = t.media.size() + t.id.size() + t.adaptation_id.size() + t.codec.size() +
                        t.language.size() + t.label.size() + t.initialization.url.size() +
                        t.index.url.size() + t.routes.capacity() * sizeof(Route);
    for (const auto &route : t.routes)
        bytes += route.base.size();
    if (t.runs)
        bytes += t.runs->capacity() * sizeof(Run);
    if (t.entries)
    {
        bytes += t.entries->capacity() * sizeof(Resource);
        for (const auto &entry : *t.entries)
            bytes += entry.url.size() + entry.xml_base.size();
    }
    return bytes;
}

std::size_t MenuBytes(const Choices &choices)
{
    std::size_t bytes = sizeof(Choices) + choices.video.capacity() * sizeof(Video) +
                        choices.audio.capacity() * sizeof(Audio) +
                        choices.captions.capacity() * sizeof(Caption);
    for (const auto &item : choices.audio)
        bytes += TrackBytes(item.track);
    for (const auto &item : choices.captions)
        bytes += TrackBytes(item.track) + item.info.title.size() + item.info.language.size();
    return bytes;
}
} // namespace

History::History(std::size_t capacity, Time duration)
    : capacity_(capacity), duration_(duration),
      storage_(capacity && capacity <= Timeshift::max_bytes && duration > 0 ? MapRing(capacity)
                                                                            : nullptr)
{
}

History::~History()
{
    UnmapRing(storage_, capacity_);
}

History::Window History::window() const
{
    std::lock_guard lock(mutex_);
    return window_;
}

void History::append(Batch &batch)
{
    // The MPD presentation origin spans Periods. A backwards reset, unlike
    // a normal Period cut, invalidates the old mapping from time to packets.
    if ((!records_.empty() && batch.start_us < records_.back().start) || batch.bytes > capacity_)
    {
        records_.clear();
        keys_.clear();
        index_bytes_ = 0;
    }
    batch.sequence = next_++;
    if (storage_ && batch.bytes <= capacity_)
    {
        // Charge each shared menu only to the last batch that owns it.
        std::size_t menu_bytes = 0;
        if (!records_.empty() && batch.choices == records_.back().choices)
            menu_bytes = std::exchange(records_.back().menu_bytes, 0);
        else if (batch.choices)
        {
            menu_bytes = MenuBytes(*batch.choices);
            index_bytes_ += menu_bytes;
        }
        auto &record = records_.emplace_back(Record{tail_,
                                                    batch.start_us,
                                                    batch.end_us,
                                                    batch.period_us,
                                                    batch.format,
                                                    batch.choices,
                                                    {},
                                                    menu_bytes});
        record.packets.reserve(batch.samples.size());
        index_bytes_ += sizeof(Record) + record.packets.capacity() * sizeof(Packet);
        for (const auto &sample : batch.samples)
        {
            const auto size = sample.data.size();
            const auto at = tail_ % capacity_;
            const auto head = std::min(size, capacity_ - at);
            if (head)
                std::memcpy(storage_ + at, sample.data.data(), head);
            if (head < size)
                std::memcpy(storage_, sample.data.data() + head, size - head);
            if (sample.video && sample.independent)
                keys_.push_back({batch.sequence, record.packets.size(), sample.pts_us});
            record.packets.push_back({sample.pts_us, sample.dts_us, sample.duration_us, size,
                                      sample.video, sample.independent});
            tail_ += size;
        }
        while (records_.size() > 1 &&
               (records_.size() > 16384 || batch.end_us - records_.front().start > duration_ ||
                tail_ - records_.front().offset > capacity_ ||
                index_bytes_ + keys_.size() * sizeof(Position) > max_metadata))
        {
            const auto &old = records_.front();
            index_bytes_ -=
                sizeof(Record) + old.packets.capacity() * sizeof(Packet) + old.menu_bytes;
            records_.pop_front();
            while (!keys_.empty() && keys_.front().sequence < oldest())
                keys_.pop_front();
        }
        // An unusually long batch may by itself cover the whole window.
        while (!keys_.empty() && batch.end_us - keys_.front().pts > duration_)
            keys_.pop_front();
    }
    std::lock_guard lock(mutex_);
    window_ = {keys_.empty() ? -1 : keys_.front().pts, batch.end_us};
}

std::optional<History::Position> History::seek(Time target) const
{
    if (keys_.empty())
        return {};
    // Go Live leaves enough common A/V for the normal startup reserve.
    if (target >= records_.back().end)
        target = records_.back().end - startup_us;
    for (auto it = keys_.rbegin(); it != keys_.rend(); ++it)
        if (it->pts <= target)
            return *it;
    return keys_.front();
}

bool History::read(std::uint64_t sequence, Batch &out, const Position *start) const
{
    if (sequence < oldest() || sequence >= next_ || (start && start->sequence != sequence))
        return false;
    const auto &record = records_[sequence - oldest()];
    out = {};
    out.sequence = sequence;
    out.format = record.format;
    out.start_us = start ? start->pts : record.start;
    out.end_us = record.end;
    out.period_us = record.period;
    out.choices = record.choices;
    auto offset = record.offset;
    for (std::size_t i = 0; i < record.packets.size(); ++i)
    {
        const auto &p = record.packets[i];
        const auto at = offset % capacity_;
        offset += p.bytes;
        // Retain video in decode order, including reordered pictures. Audio
        // can straddle the keyframe even when it precedes it in the batch.
        if (start && (p.video ? i < start->sample : p.pts <= start->pts - p.duration))
            continue;
        auto &sample =
            out.samples.emplace_back(Sample{p.pts, p.dts, p.duration, {}, p.video, p.key});
        const auto head = std::min(p.bytes, capacity_ - at);
        sample.data.reserve(p.bytes);
        sample.data.insert(sample.data.end(), storage_ + at, storage_ + at + head);
        if (head < p.bytes)
            sample.data.insert(sample.data.end(), storage_, storage_ + (p.bytes - head));
        out.bytes += p.bytes;
    }
    return true;
}
} // namespace iptv::dash
