// ProsperoTV - Incremental CMAF framing, replay and sample continuity.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_cmaf.h"
#include "iptv_dash_internal.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <time.h>

namespace iptv::dash
{
namespace
{
using Bytes = ChunkFramer::Bytes;

Time Now()
{
    timespec value{};
    clock_gettime(CLOCK_MONOTONIC, &value);
    return value.tv_sec * second + value.tv_nsec / 1000;
}

std::uint64_t Number(Bytes bytes)
{
    std::uint64_t n = 0;
    for (auto byte : bytes)
        n = (n << 8) | byte;
    return n;
}

struct Box
{
    std::string_view type;
    std::size_t header = 0, size = 0;
};

ChunkFramer::State Header(Bytes data, std::size_t limit, Box &box)
{
    using State = ChunkFramer::State;
    if (data.size() < 8)
        return State::need_input;
    auto size = Number(data.first(4));
    box.type = {reinterpret_cast<const char *>(data.data() + 4), 4};
    box.header = size == 1 ? 16 : 8;
    if (data.size() < box.header)
        return State::need_input;
    if (size == 1)
        size = Number(data.subspan(8, 8));
    if (size < box.header || size > limit)
        return State::invalid;
    box.size = static_cast<std::size_t>(size);
    return data.size() < size ? State::need_input : State::ready;
}

bool Child(Bytes &data, Box &box, Bytes &payload)
{
    if (Header(data, data.size(), box) != ChunkFramer::State::ready)
        return false;
    payload = data.subspan(box.header, box.size - box.header);
    data = data.subspan(box.size);
    return true;
}

// Slicing a moof away from previous bytes is safe only for relative
// addressing. Check the declaration as well as the packets returned by MOV.
bool SampleCount(Bytes chunk, unsigned &count)
{
    const auto size = chunk.size();
    Box box;
    Bytes moof;
    if (!Child(chunk, box, moof) || box.type != "moof")
        return false;
    Bytes media;
    while (!chunk.empty())
    {
        if (!Child(chunk, box, media))
            return false;
    }
    if (box.type != "mdat" || media.empty())
        return false;
    const auto first_byte = size - media.size();
    unsigned boxes = 0;
    bool track = false, header = false, clock = false;
    while (!moof.empty())
    {
        Bytes traf;
        if (++boxes > 4096 || !Child(moof, box, traf))
            return false;
        if (box.type != "traf")
            continue;
        if (track)
            return false;
        track = true;
        while (!traf.empty())
        {
            Bytes payload;
            if (++boxes > 4096 || !Child(traf, box, payload))
                return false;
            if (box.type == "tfhd")
            {
                if (header || payload.size() < 8 || (Number(payload.first(4)) & 1))
                    return false;
                header = true;
            }
            else if (box.type == "tfdt")
            {
                if (clock || payload.size() < 8 || payload[0] > 1 ||
                    (payload[0] && payload.size() < 12))
                    return false;
                clock = true;
            }
            else if (box.type == "trun")
            {
                if (payload.size() < 8)
                    return false;
                if (Number(payload.first(4)) & 1)
                {
                    if (payload.size() < 12)
                        return false;
                    const auto offset = Number(payload.subspan(8, 4));
                    if (offset < first_byte || offset >= size)
                        return false;
                }
                else if (!count)
                    return false;
                const auto samples = Number(payload.subspan(4, 4));
                if (!samples || samples > 16384 - count)
                    return false;
                count += static_cast<unsigned>(samples);
            }
        }
    }
    return track && header && clock && count;
}
} // namespace

Time AvailabilityWait(const Route &route, const Segment &ref, Time now)
{
    if (now == maximum)
        return 0;
    const Wide when =
        std::max(Wide(ref.start_us) + 1, Wide(ref.end_us) - route.availability_offset_us);
    return static_cast<Time>(std::clamp<Wide>(when - now, 0, maximum));
}

bool Available(const Route &route, const Segment &ref, Time now)
{
    return !AvailabilityWait(route, ref, now);
}

bool Available(const Track &track, const Segment &ref, Time now)
{
    if (track.routes.empty())
        return ref.end_us <= now;
    return std::any_of(track.routes.begin(), track.routes.end(),
                       [&](const auto &route) { return Available(route, ref, now); });
}

bool ChunkFramer::feed(Bytes bytes)
{
    if (bad_ || pending_)
        return false;
    const auto replay = std::min(committed_ - replay_, bytes.size());
    if (replay && std::memcmp(bytes_.data() + replay_, bytes.data(), replay) != 0)
    {
        bad_ = true;
        return false;
    }
    replay_ += replay;
    bytes = bytes.subspan(replay);
    if (bytes.size() > max_bytes - bytes_.size())
    {
        bad_ = true;
        return false;
    }
    // Geometric growth must not turn a near-limit response into a larger
    // reservation as more bytes arrive.
    const auto needed = bytes_.size() + bytes.size();
    if (needed > bytes_.capacity())
        bytes_.reserve(std::min(max_bytes, std::max(needed, 2 * bytes_.capacity())));
    if (!bytes.empty())
        bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
    return true;
}

ChunkFramer::State ChunkFramer::next(Bytes &chunk)
{
    chunk = {};
    if (bad_ || pending_)
        return State::invalid;
    if (replay_ < committed_)
        return State::need_input;
    while (parsed_ < bytes_.size())
    {
        Box box;
        const auto status = Header(Bytes(bytes_).subspan(parsed_), max_bytes - parsed_, box);
        if (status == State::need_input)
            return status;
        if (status == State::invalid || ++boxes_ > 4096)
            break;
        if (box.type == "moof")
        {
            if (movie_ || pairs_ >= 512)
                break;
            movie_ = true;
            start_ = parsed_;
        }
        else if (box.type == "mdat")
        {
            if (!movie_ || box.size == box.header)
                break;
            parsed_ += box.size;
            chunk = Bytes(bytes_).subspan(start_, parsed_ - start_);
            pending_ = true;
            return State::ready;
        }
        else if (box.type != "styp" && box.type != "sidx" && box.type != "ssix" &&
                 box.type != "emsg" && box.type != "prft" && box.type != "free" &&
                 box.type != "skip" && box.type != "mfra")
            break;
        parsed_ += box.size;
        // Retain even the intervening padding. trun offsets refer to its
        // original position between moof and mdat.
    }
    if (parsed_ == bytes_.size())
        return State::need_input;
    bad_ = true;
    return State::invalid;
}

void ChunkFramer::commit()
{
    if (!pending_)
        return;
    ++pairs_;
    committed_boxes_ = boxes_;
    committed_ = replay_ = parsed_;
    pending_ = movie_ = false;
}

void ChunkFramer::restart()
{
    bytes_.resize(committed_);
    parsed_ = committed_;
    replay_ = 0;
    boxes_ = committed_boxes_;
    pending_ = movie_ = bad_ = false;
}

bool ChunkFramer::finished() const
{
    return pairs_ && !bad_ && !movie_ && !pending_ && replay_ == committed_ &&
           parsed_ == bytes_.size();
}

ChunkReader::ChunkReader(const Track &track, const Segment &ref, std::size_t route,
                         const http::RequestHeaders &headers, bool require_keyframe, bool live_tail)
    : track_(track), ref_(ref), route_(route), url_(track.segment(ref, route).url),
      need_key_(require_keyframe), headers_(headers)
{
    headers_.byte_offset = headers_.byte_end = -1;
    // A live snapshot can end inside a numbered response. Keep its full
    // sample interval and let the scheduler fence presentation at the
    // current Period end. An extension can then consume the retained tail.
    if (live_tail && ref_.parts && track_.period_end_us)
    {
        track_.period_end_us.reset();
        if (const auto full = track_.next(ref.start_us, maximum))
            ref_ = *full;
    }
}

ChunkReader::~ChunkReader()
{
    http::CloseStream(&request_);
}

Time ChunkReader::wait(Time now) const
{
    return request_.open ? 0 : AvailabilityWait(track_.routes[route_], ref_, now);
}

std::string FollowingPart(const Track &track, const Segment &ref, std::size_t route, Time now)
{
    if (!ref.parts || route >= track.routes.size() || ref.end_us >= ref.parent_end_us)
        return {};
    const auto next = track.next(ref.end_us, ref.parent_end_us);
    if (!next || next->number != ref.number || next->sub_number != ref.sub_number + 1 ||
        !Available(track.routes[route], *next, now))
        return {};
    return track.segment(*next, route).url;
}

bool ChunkReader::open(Time now, bool dynamic)
{
    if (request_.open)
        return true;
    if (url_.empty())
        return false;
    // Encoder waits do not measure the viewer's available bandwidth.
    paced_ = dynamic && (now == maximum || ref_.end_us > now);
    const auto following =
        paced_ || retries_ ? std::string{} : FollowingPart(track_, ref_, route_, now);
    const auto began = Now();
    if (reader_.Open(url_.c_str(), following.empty() ? nullptr : following.c_str(), &request_,
                     "*/*") != http::Status::ok)
        return false;
    if (request_.http_status != 200 || request_.size > static_cast<Time>(ChunkFramer::max_bytes))
    {
        http::CloseStream(&request_);
        return false;
    }
    received_ = 0;
    network_us_ = elapsed = Now() - began;
    return true;
}

ChunkReader::Result ChunkReader::interrupted(std::string &error)
{
    http::CloseStream(&request_);
    error = "DASH chunk transfer was interrupted.";
    if (!committed())
        return Result::retry;
    if (++retries_ > 2)
        return Result::lost;
    framer_.restart();
    return Result::retry;
}

ChunkReader::Result ChunkReader::invalid(std::string &error)
{
    error = "Invalid or inconsistent DASH chunk.";
    return committed() ? Result::lost : Result::invalid;
}

ChunkReader::Result ChunkReader::finish(std::string &error)
{
    if (!framer_.finished() ||
        (request_.size >= 0 && received_ != static_cast<std::size_t>(request_.size)))
        return interrupted(error);

    if (ref_.parts && ref_.end_us < ref_.parent_end_us)
    {
        const auto next = track_.next(ref_.end_us, ref_.parent_end_us);
        if (!next || next->number != ref_.number || next->tick != ref_.tick ||
            next->sub_number != ref_.sub_number + 1)
            return invalid(error);
        http::CloseStream(&request_);
        ref_ = *next;
        url_ = track_.segment(ref_, route_).url;
        advanced_ = true;
        retries_ = 0;
        framer_ = {};
        return Result::next_part;
    }
    // Part lengths are only estimates. A reference picture at the end of
    // one URL can depend on presentation slots filled by the next URL.
    if (!pending_.samples.empty() || !shown_until_ ||
        Wide(*shown_until_) + join_tolerance < ref_.end_us)
        return interrupted(error);
    return Result::done;
}

bool ChunkReader::decode(Bytes init, Bytes chunk, Fragment &out, std::string &error)
{
    unsigned count = 0;
    ChunkTiming timing;
    Fragment part;
    auto bounds = ref_;
    if (ref_.parts)
    {
        bounds.start_us = ref_.parent_start_us;
        bounds.end_us = ref_.parent_end_us;
    }
    if (!SampleCount(chunk, count) || !Extract(track_, bounds, init, chunk, part, error, &timing) ||
        timing.packets != count ||
        (next_dts_ && (Wide(timing.first_dts) < Wide(*next_dts_) - 1000 ||
                       Wide(timing.first_dts) > Wide(*next_dts_) + 1000)))
        return false;
    next_dts_ = timing.next_dts;
    if (part.samples.empty())
        return true;
    if (need_key_ && !part.samples.front().independent)
        return false;
    need_key_ = false;

    // Decode order may put a future reference picture before B-frames in
    // the next chunk. Publish only the longest continuous decode prefix.
    if (pending_.samples.size() + part.samples.size() > 16384 ||
        pending_.bytes + part.bytes > ChunkFramer::max_bytes)
        return false;
    pending_.bytes += part.bytes;
    for (auto &s : part.samples)
        pending_.samples.push_back(std::move(s));
    Time first = maximum, last = 0;
    Wide duration = 0;
    std::size_t ready = 0, index = 0;
    for (const auto &s : pending_.samples)
    {
        ++index;
        first = std::min(first, s.pts_us);
        last = std::max(last, s.pts_us + s.duration_us);
        duration += s.duration_us;
        if (shown_until_ && first < *shown_until_ - 1000)
            return false;
        if (shown_until_ && first > Wide(*shown_until_) + 1000)
            continue;
        if (Wide(last) - first <= duration + 1000)
            ready = index;
    }
    if (!ready)
        return pending_.samples.size() <= 128;
    std::vector<std::pair<Time, Time>> spans;
    spans.reserve(ready);
    out = {};
    out.format = part.format;
    for (std::size_t i = 0; i < ready; ++i)
    {
        auto &s = pending_.samples.front();
        spans.emplace_back(s.pts_us, s.duration_us);
        out.bytes += s.data.size();
        pending_.bytes -= s.data.size();
        out.samples.push_back(std::move(s));
        pending_.samples.pop_front();
    }
    std::sort(spans.begin(), spans.end());
    auto end = spans.front().first;
    for (auto [at, length] : spans)
    {
        if (at - end > 1000 || end - at > 1000)
            return false;
        end = at + length;
    }
    out.start_us = spans.front().first;
    out.end_us = std::min(end, track_.period_end_us.value_or(maximum));
    shown_until_ = out.end_us;
    return out.end_us > out.start_us;
}

ChunkReader::Result ChunkReader::read(const std::atomic<bool> &stop, Time now, bool dynamic,
                                      Bytes init, Fragment &out, std::string &error)
{
    transferred = 0;
    out = {};
    if (stop || !open(now, dynamic))
        return interrupted(error);
    std::array<std::uint8_t, 32768> bytes;
    while (!stop)
    {
        Bytes chunk;
        const auto state = framer_.next(chunk);
        if (state == ChunkFramer::State::invalid)
            return invalid(error);
        if (state == ChunkFramer::State::ready)
        {
            if (!decode(init, chunk, out, error))
                return invalid(error);
            framer_.commit();
            if (out.samples.empty())
                continue;
            if (paced_ || retries_)
                elapsed = 0;
            return Result::media;
        }
        const auto began = Now();
        const auto n = http::ReadStream(&request_, bytes.data(), bytes.size());
        const auto waited = Now() - began;
        elapsed += waited;
        network_us_ += waited;
        // Bound a trickle even when every read beats the normal idle timeout.
        // Time blocked behind the decoder or the other track is excluded.
        const auto budget = std::min(ref_.end_us - ref_.start_us, 50 * second) + 10 * second;
        if (n < 0 || network_us_ > budget)
            return interrupted(error);
        if (n == 0)
            return finish(error);
        received_ += n;
        transferred += n;
        if (!framer_.feed(Bytes(bytes).first(n)))
            return invalid(error);
    }
    return interrupted(error);
}
} // namespace iptv::dash
