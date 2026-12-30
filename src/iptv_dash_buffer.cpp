// ProsperoTV - Common presentation coverage and live startup.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include "iptv_dash_cmaf.h"
#include "iptv_dash_internal.h"

#include <algorithm>

namespace iptv::dash
{
void Cadence::observe(Time now)
{
    if (last_ >= 0)
    {
        const auto gap = now - last_;
        if (gap < 650000)
            return; // More chunks from the same publication.
        if (gap <= 10 * second)
        {
            gaps_[next_] = gap;
            next_ = (next_ + 1) % gaps_.size();
            count_ = std::min<unsigned>(count_ + 1, gaps_.size());
        }
    }
    last_ = now;
}

Time Cadence::target(Time segment, Time update) const
{
    Time interval = std::max(segment, update > 0 && update <= 10 * second ? update : 0);
    if (count_ >= 4)
    {
        auto sorted = gaps_;
        std::sort(sorted.begin(), sorted.begin() + count_);
        interval = std::max(interval, sorted[(95 * count_ - 1) / 100]);
    }
    return std::max(startup_us, std::min(interval, 10 * second) + 750000);
}

std::optional<Start> FindStart(const Track &video, const Track *audio, Time floor, Time edge,
                               Time desired, Time reserve)
{
    if (floor < 0 || floor >= edge)
        return {};
    // A longer video tail is unavailable for playback until audio catches up.
    const auto common =
        std::min(video.end().value_or(edge), audio ? audio->end().value_or(edge) : edge);
    desired = std::clamp(desired, floor, edge);
    const auto begin = std::max(floor, desired - 12 * second);
    auto v = video.next(begin, edge);
    auto a = audio ? audio->next(begin, edge) : std::optional<Segment>{};
    std::optional<Start> first, preferred;
    // Walk disjoint heads forward in this call. Replanning from the same
    // first segment on every refresh can permanently stall a channel.
    for (unsigned steps = 0; steps < 4096 && v && (!audio || a); ++steps)
    {
        if (!v->independent || v->start_us < floor || (a && v->end_us <= a->start_us))
        {
            const auto next = v->parts && !video.independent_cadence ? v->parent_end_us : v->end_us;
            v = video.next(a ? std::max(next, a->start_us) : next, edge);
            continue;
        }
        if (a && a->end_us <= v->start_us)
        {
            a = audio->next(v->start_us, edge);
            continue;
        }
        if (a && a->end_us - v->start_us <= join_tolerance)
        {
            const auto next = audio->next(a->end_us, edge);
            if (next && next->start_us - v->start_us <= join_tolerance &&
                next->start_us < v->end_us)
                a = next;
        }
        if (!Available(video, *v, edge) || (a && !Available(*audio, *a, edge)))
            break;
        const Time position = a ? std::max(v->start_us, a->start_us) : v->start_us;
        Start pair{*v, a, position};
        if (!first)
            first = pair;
        if (v->start_us > desired)
            break;
        if (std::min(common, edge) - position >= reserve)
            preferred = pair;
        v = video.next(v->end_us, edge);
    }
    return preferred ? preferred : first;
}

Time Ready(const std::deque<Batch> &queue)
{
    if (queue.empty())
        return 0;
    const auto &first = queue.front();
    Time end = first.start_us;
    for (const auto &batch : queue)
    {
        if (batch.period_us != first.period_us || batch.start_us - end > 1000)
            break;
        end = std::max(end, batch.end_us);
    }
    return end - first.start_us;
}

bool TakePair(Fragment &video, Fragment *audio, Time period, Batch &batch, Time limit)
{
    const Time start = audio ? std::max(video.start_us, audio->start_us) : video.start_us;
    const Time end = std::min(limit, audio ? std::min(video.end_us, audio->end_us) : video.end_us);
    if (start >= end)
        return false;
    batch.period_us = period;
    batch.start_us = start;
    batch.end_us = end;
    batch.format = video.format;
    if (audio)
    {
        batch.format.audio_pid = 2;
        batch.format.audio_stream_type = audio->format.audio_stream_type;
        batch.format.audio_sample_rate = audio->format.audio_sample_rate;
        batch.format.audio_channels = audio->format.audio_channels;
    }
    const auto take = [&](Fragment &track)
    {
        const auto size = track.samples.front().data.size();
        batch.bytes += size;
        track.bytes -= size;
        batch.samples.push_back(std::move(track.samples.front()));
        track.samples.pop_front();
    };
    // Keep each elementary stream in decode order. A B-frame's presentation
    // timestamp need not be monotonic. Carry unmatched tails to the next pair.
    for (;;)
    {
        const bool v = !video.samples.empty() && video.samples.front().pts_us < limit &&
                       (video.end_us == end || video.samples.front().dts_us < end);
        const bool a = audio && !audio->samples.empty() && audio->samples.front().pts_us < limit &&
                       (audio->end_us == end || audio->samples.front().dts_us < end);
        if (!v && !a)
            break;
        if (v && (!a || video.samples.front().dts_us <= audio->samples.front().dts_us))
            take(video);
        else
            take(*audio);
    }
    video.start_us = end;
    if (audio)
        audio->start_us = end;
    // A decoded packet may span the other track's boundary. Its final
    // milliseconds still count, but the packet must never be submitted twice.
    return true;
}
} // namespace iptv::dash
