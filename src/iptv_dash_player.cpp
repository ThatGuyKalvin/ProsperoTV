// ProsperoTV - DASH manifest refresh and bounded sample delivery.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include "iptv_dash_history.h"
#include "iptv_dash_cmaf.h"
#include "iptv_dash_internal.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <time.h>

extern "C" int sceKernelUsleep(std::uint32_t);
extern "C" int scePthreadCreate(void **, const void *, void *(*)(void *), void *, const char *);
extern "C" int scePthreadJoin(void *, void **);
extern "C" void tv_http_set_interrupt(bool (*)(void *), void *);

namespace iptv::dash
{
bool Fetch(const http::RequestHeaders &request_headers, const std::atomic<bool> &stop,
           const Resource &resource, std::size_t cap, std::vector<std::uint8_t> &out,
           std::string *effective, Time *size, bool manifest)
{
    if (resource.url.empty() || stop)
        return false;
    auto headers = request_headers;
    headers.byte_offset = headers.byte_end = -1;
    if (resource.range)
    {
        const auto [first, last] = *resource.range;
        if (first < 0 || last < first || last - first >= static_cast<Time>(cap))
            return false;
        headers.byte_offset = first;
        headers.byte_end = last;
        cap = last - first + 1;
    }
    http::StreamRequest request{};
    if (http::OpenStream(resource.url.c_str(), manifest ? "application/dash+xml, */*" : "*/*",
                         &request, &headers) != http::Status::ok)
        return false;
    if (effective)
        *effective = request.effective_url;
    if (size)
        *size = request.size;
    out.clear();
    bool ok = false;
    if (resource.range || request.size <= static_cast<Time>(cap))
    {
        if (resource.range || request.size > 0)
            out.reserve(resource.range ? cap : static_cast<std::size_t>(request.size));
        while (!stop)
        {
            const auto offset = out.size();
            const auto length = std::min<std::size_t>(65536, cap - offset + 1);
            out.resize(offset + length);
            const int n = http::ReadStream(&request, out.data() + offset, length);
            out.resize(offset + std::max(n, 0));
            if (n <= 0 || out.size() > cap)
            {
                ok = n == 0 && offset && (!resource.range || offset == cap);
                break;
            }
        }
    }
    http::CloseStream(&request);
    return ok;
}

namespace
{
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t max_queue = 48 * 1024 * 1024;
constexpr Time recovery_timeout = 25 * second;

Time Now(int clock = CLOCK_MONOTONIC)
{
    timespec value{};
    clock_gettime(clock, &value);
    return value.tv_sec * second + value.tv_nsec / 1000;
}

// The native decoder can block while its own queue is full. Network reads
// continue on one worker, using the player's normal HTTP session.
struct Transfer
{
    iptv_hls_quality_t quality{};
    std::uint64_t bytes = 0;
    Time elapsed = 0;
};
struct Buffer
{
    std::atomic<bool> stop{false};
    std::atomic<bool> playing{false};
    std::mutex mutex;
    std::deque<Batch> ready;
    std::size_t bytes = 0;
    Time target = startup_us, sealed = -1, last_end = -1;
    bool done = false, closed = false;
    std::atomic<bool> switching{false};
    std::uint32_t request = 0;
    std::optional<Batch> pending;
    bool restore = false;
    Time position = 0;
    Transfer transfer;
    History *history = nullptr;
    std::uint64_t next = 1;

    void discard()
    {
        bytes -= ready.front().bytes;
        ready.pop_front();
    }

    bool needsKeyframe() const
    {
        // The live queue may still own the next batch after a large
        // manifest snapshot has shortened the replay history.
        return history && (history->request || (next < history->oldest() &&
                                                (ready.empty() || ready.front().sequence != next)));
    }

    bool finished()
    {
        std::lock_guard lock(mutex);
        if (!done || switching || pending)
            return false;
        if (needsKeyframe())
            return history->window().first < 0;
        return ready.empty() && (!history || next >= history->next());
    }

    // The foreground owns the partially submitted batch. Give its remaining
    // samples back to the producer before asking it to replace any audio.
    bool change(Batch &batch, std::uint32_t pid, Time from, bool restoring = false)
    {
        std::lock_guard lock(mutex);
        if (closed)
            return false;
        request = pid;
        position = from;
        // A reply belongs to the current reader position. The live window
        // can keep moving while the producer services the request.
        pending = std::move(batch);
        restore = restoring;
        switching = true;
        return true;
    }

    void downloaded(const iptv_hls_quality_t &quality, std::uint64_t size, Time elapsed)
    {
        std::lock_guard lock(mutex);
        if (!SameQuality(quality, transfer.quality))
            transfer = {quality};
        transfer.bytes += size;
        transfer.elapsed += elapsed;
    }

    bool full() const
    {
        return bytes >= max_queue || ready.size() >= 512 ||
               (!ready.empty() && ready.back().end_us - ready.front().start_us >= max_ahead_us);
    }

    bool push(Batch batch, Time reserve)
    {
        while (!stop)
        {
            {
                std::lock_guard lock(mutex);
                // The live reader must keep following the MPD while the
                // viewer is paused or watching older samples. The ordinary
                // queue remains the fast path and the startup reserve.
                if (history && playing && batch.choices->dynamic && !switching)
                    while (!ready.empty() && (full() || bytes + batch.bytes > max_queue))
                        discard();
                if (switching || ready.empty() || (!full() && bytes + batch.bytes <= max_queue))
                {
                    if (history && !batch.sequence)
                        history->append(batch);
                    if (ready.empty())
                        target = reserve;
                    bytes += batch.bytes;
                    ready.push_back(std::move(batch));
                    return true;
                }
                // A byte limit must never leave startup waiting for more data.
                target = 0;
            }
            sceKernelUsleep(5000);
        }
        return false;
    }

    bool pop(Batch &batch, bool &starting, Time &since, Time &reset)
    {
        std::lock_guard lock(mutex);
        if (switching)
            return false;
        if (pending)
        {
            batch = std::move(*pending);
            pending.reset();
            return true;
        }
        if (history)
        {
            if (needsKeyframe())
            {
                const auto target = history->request.value_or(0);
                const auto start = history->seek(target);
                if (!start || !history->read(start->sequence, batch, &*start))
                    return false;
                if (!history->request)
                    history->expired = true;
                history->request.reset();
                next = start->sequence + 1;
                while (!ready.empty() && ready.front().sequence < next)
                    discard();
                reset = target >= history->window().end ? start->pts : std::max(start->pts, target);
                starting = false;
                since = 0;
                last_end = batch.end_us;
                return true;
            }
            if (next < history->next() && (ready.empty() || next < ready.front().sequence))
            {
                if (!history->read(next, batch))
                    return false;
                ++next;
                last_end = batch.end_us;
                return true;
            }
        }
        if (ready.empty())
            return false;
        if (last_end >= 0 && ready.front().start_us - last_end > join_tolerance)
            starting = true;
        if (starting && !done && !full() && ready.front().period_us > sealed)
        {
            const auto reserve = Ready(ready);
            // If a hole has already arrived, further appends can't grow this
            // prefix. Drain it, then build a fresh reserve at the next start.
            if (reserve < target && reserve >= ready.back().end_us - ready.front().start_us)
            {
                if (reserve < startup_us)
                    return false;
                if (!since)
                    since = Now();
                if (Now() - since < 200000)
                    return false;
            }
        }
        starting = false;
        playing = true;
        since = 0;
        bytes -= ready.front().bytes;
        batch = std::move(ready.front());
        if (history)
            next = batch.sequence + 1;
        last_end = batch.end_us;
        ready.pop_front();
        return true;
    }
};

struct Cursor
{
    Time at = 0;
    Bytes init;
    std::optional<Track> indexed;
    Resource cached;
    Fragment fragment;
    std::unique_ptr<ChunkReader> partial;
    std::size_t next_route = 0;
    bool first = true;
};

enum class Result
{
    progress,
    wait,
    retry,
    lost,
    end,
    failed
};

class Session
{
  public:
    Session(const char *url, const http::RequestHeaders &headers, std::string initial,
            const Options &options, const Sink &sink)
        : url_(url), headers_(headers), initial_(std::move(initial)), selection_(options),
          start_us_(options.start_us), sink_(sink)
    {
        buffer.history = sink.history;
        if (!headers_.credential_origin)
            headers_.credential_origin = url;
    }
    Buffer buffer;
    std::string error;

    static void *produce(void *context)
    {
        auto &self = *static_cast<Session *>(context);
        tv_http_set_interrupt([](void *arg)
                              { return static_cast<Session *>(arg)->buffer.stop.load(); }, context);
        self.run();
        tv_http_set_interrupt(nullptr, nullptr);
        std::lock_guard lock(self.buffer.mutex);
        self.buffer.done = self.buffer.closed = true;
        self.buffer.switching = false;
        return nullptr;
    }

  private:
    std::string url_;
    http::RequestHeaders headers_;
    std::string initial_;
    Selection selection_;
    Time start_us_;
    const Sink &sink_;
    std::shared_ptr<Choices> choices_;
    std::deque<Batch> rework_;
    Time audio_period_ = -1;
    std::uint32_t audio_pid_ = 0;
    bool produced_ = false;
    unsigned missing_video_ = 0;
    Manifest mpd_;
    std::size_t period_ = 0;
    Cursor video_, audio_;
    Cursor replay_audio_;
    Time replay_period_ = -1, replay_end_ = -1;
    std::uint32_t replay_pid_ = 0;
    bool started_ = false, with_audio_ = false, joining_ = true;
    Time refresh_at_ = 0, reserve_ = startup_us, segment_us_ = 0;
    Time poll_us_ = 250000;
    std::optional<Time> frontier_, resume_at_;
    bool rechecked_ = false;
    Cadence cadence_;

    bool fetch(const Resource &resource, std::size_t cap, Bytes &out,
               std::string *effective = nullptr, Time *size = nullptr)
    {
        return Fetch(headers_, buffer.stop, resource, cap, out, effective, size,
                     effective != nullptr);
    }

    // This is the presentation clock. Apply early availability separately
    // for each media route, without shifting the chosen live position.
    Time limit() const
    {
        if (mpd_.dynamic && mpd_.availability_start_us)
            return std::max<Time>(0, Now(CLOCK_REALTIME) - *mpd_.availability_start_us);
        return maximum;
    }

    Time delay(const Period &p) const
    {
        const auto value = p.service.target_us.value_or(
            mpd_.service.target_us.value_or(mpd_.delay_us.value_or(4 * second)));
        return std::max<Time>(2 * second, value);
    }

    // An unchanged explicit index can be a cache hit just before publication.
    // Allow one earlier check at low reserve, then respect the normal cadence.
    void publication(Time request_time)
    {
        const auto &p = mpd_.periods[period_];
        const auto *v = selectedVideo(p, *choices_);
        const auto *a = selectedAudio(*choices_);
        if (!mpd_.dynamic || !v || !v->end() || (a && !a->end()))
            return;
        const auto edge = a ? std::min(*v->end(), *a->end()) : *v->end();
        if (!frontier_ || edge > *frontier_)
        {
            frontier_ = edge;
            rechecked_ = false;
            cadence_.observe(request_time);
        }
        else if (edge == *frontier_ && !rechecked_)
        {
            std::lock_guard lock(buffer.mutex);
            if (Ready(buffer.ready) < reserve_)
            {
                rechecked_ = true;
                refresh_at_ = std::min(refresh_at_, request_time + 500000);
            }
        }
    }

    static const Track *selectedVideo(const Period &p, const Choices &choices)
    {
        return choices.selected < choices.video.size()
                   ? &p.tracks[choices.video[choices.selected].index]
                   : nullptr;
    }

    const Track *selectedAudio(const Choices &choices) const
    {
        const auto *item = choices.find(selection_.preferred(choices));
        return item ? &item->track : nullptr;
    }

    bool refresh()
    {
        const auto request_time = Now();
        std::string effective = url_, xml;
        xml.swap(initial_);
        if (xml.empty())
        {
            Bytes bytes;
            if (!fetch({url_, {}}, max_manifest_bytes, bytes, &effective))
            {
                error = "DASH manifest request failed.";
                return false;
            }
            xml.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        }
        Manifest next;
        if (!Parse(xml, effective, next, error, mpd_.periods.empty() ? nullptr : &mpd_))
            return false;
        for (auto &period : next.periods)
        {
            const bool audio = period.select(Kind::audio);
            std::erase_if(period.tracks, [](const Track &t) { return !Selection::supported(t); });
            if (audio && !period.select(Kind::audio))
                period.tracks.clear();
        }
        if (mpd_.periods.empty() &&
            std::none_of(next.periods.begin(), next.periods.end(),
                         [](const Period &p) { return p.select(Kind::video) != nullptr; }))
        {
            error = "No compatible clear DASH video is available.";
            return false;
        }
        const bool joining = mpd_.periods.empty();
        std::size_t index = 0;
        std::shared_ptr<Choices> revision;
        if (!joining)
        {
            const auto &old = mpd_.periods[period_];
            while (index < next.periods.size() && next.periods[index].start_us < old.start_us)
                ++index;
            if (index == next.periods.size())
                return false;
            const auto &current = next.periods[index];
            if (current.start_us == old.start_us)
            {
                revision = selection_.choices(next, index);
                for (const auto kind : {Kind::video, Kind::audio})
                {
                    if (kind == Kind::audio && !with_audio_)
                        continue;
                    const auto *track = kind == Kind::video ? selectedVideo(current, *revision)
                                                            : selectedAudio(*revision);
                    const auto *before = kind == Kind::video ? selectedVideo(old, *choices_)
                                                             : selectedAudio(*choices_);
                    if (!track)
                        return false;
                    if (!started_ || !before || !before->end() || !track->end())
                        continue;
                    // A newly declared Period cut can shorten the old tail.
                    // Do not roll back a live index just because a cache is stale.
                    const auto expected =
                        index + 1 < next.periods.size()
                            ? std::min(*before->end(), next.periods[index + 1].start_us)
                            : *before->end();
                    if (expected - *track->end() > join_tolerance)
                        return false;
                }
            }
            else
            {
                seal(old.start_us);
                started_ = false;
            }
        }
        if (!next.locations.empty())
            url_ = next.locations.front();
        mpd_ = std::move(next);
        period_ = index;
        if (joining && mpd_.dynamic)
        {
            // A future ad Period can be advertised before it has any samples.
            const auto now = limit();
            for (std::size_t i = mpd_.periods.size(); i-- > 0;)
            {
                const auto &p = mpd_.periods[i];
                const auto *video = p.select(Kind::video);
                if (!video || p.start_us >= now)
                    continue;
                const auto *audio = p.select(Kind::audio);
                if (i && !audio && mpd_.periods[i - 1].select(Kind::audio))
                    continue;
                const auto first = video->next(p.start_us, now);
                const auto sound = audio ? audio->next(p.start_us, now) : first;
                if (first && Available(*video, *first, now) && sound &&
                    (!audio || Available(*audio, *sound, now)))
                {
                    period_ = i;
                    break;
                }
            }
        }
        if (joining && !mpd_.dynamic && start_us_)
        {
            while (period_ + 1 < mpd_.periods.size() &&
                   mpd_.periods[period_ + 1].start_us <= start_us_)
                ++period_;
        }
        choices_ = revision ? std::move(revision) : selection_.choices(mpd_, period_);
        refresh_at_ = request_time +
                      std::clamp<Time>(mpd_.update_us.value_or(2 * second), 250000, 10 * second);
        publication(request_time);
        error.clear();
        return true;
    }

    const Track *index(const Track *selected, Cursor &cursor)
    {
        if (!selected || selected->address != Address::base || selected->runs)
            return selected;
        if (cursor.indexed && cursor.indexed->id == selected->id &&
            cursor.indexed->period_start_us == selected->period_start_us &&
            cursor.indexed->index_resource().url == selected->index_resource().url &&
            cursor.indexed->index.range == selected->index.range)
            return &*cursor.indexed;
        Track track = *selected;
        Bytes bytes;
        Time size = -1;
        if (!fetch(track.index_resource(), max_index_bytes, bytes, nullptr, &size) ||
            !track.attach_sidx(bytes, size))
            return nullptr;
        cursor.indexed = std::move(track);
        return &*cursor.indexed;
    }

    bool start(const Period &p, const Track &v, const Track *a, Time now)
    {
        const auto video_end = v.end().value_or(now);
        const auto audio_end = a ? a->end().value_or(now) : video_end;
        const auto edge = std::min({video_end, audio_end, now});
        if (edge == maximum || edge <= p.start_us)
            return false;
        auto floor = p.start_us, desired = floor;
        const bool live = joining_ && mpd_.dynamic;
        if (live)
        {
            if (mpd_.window_us)
                floor = std::max(floor, edge - *mpd_.window_us);
            desired = std::max(floor, edge - delay(p));
        }
        if (resume_at_)
            desired = floor = std::max(floor, *resume_at_);
        else if (joining_ && start_us_ > floor && start_us_ < edge)
            desired = start_us_;
        const auto ref = v.next(desired, now);
        segment_us_ = ref ? ref->end_us - ref->start_us : 0;
        reserve_ =
            live ? cadence_.target(segment_us_,
                                   v.address == Address::numbered ? 0 : mpd_.update_us.value_or(0))
                 : startup_us;
        auto pair = FindStart(v, a, floor, std::min(now, std::max(video_end, audio_end)), desired,
                              live ? reserve_ : 0);
        if (!pair)
            return false;
        resume_at_.reset();
        video_.at = pair->video.start_us;
        if (a)
            audio_.at = pair->audio->start_us;
        with_audio_ = a != nullptr;
        audio_period_ = p.start_us;
        audio_pid_ = selection_.preferred(*choices_);
        started_ = true;
        return true;
    }

    Result read(const Track &track, Cursor &cursor, Time cutoff, bool prime = false)
    {
        if (cursor.fragment.start_us < cursor.fragment.end_us)
            return cursor.fragment.start_us >= track.period_end_us.value_or(maximum)
                       ? Result::end
                       : Result::progress;
        std::size_t route = 0;
        bool attempted = false;
        while (!buffer.stop)
        {
            if (cursor.partial)
            {
                if (prime)
                    return Result::progress;
                auto &stream = *cursor.partial;
                if (stream.start() >= track.period_end_us.value_or(maximum))
                    return Result::end;
                const auto wall = limit();
                if (const auto delay = stream.wait(wall))
                {
                    poll_us_ = std::min(poll_us_, delay);
                    return Result::wait;
                }
                const auto status = stream.read(buffer.stop, wall, mpd_.dynamic, cursor.init,
                                                cursor.fragment, error);
                using State = ChunkReader::Result;
                if (status == State::next_part)
                {
                    cursor.at = stream.start();
                    continue;
                }
                if (status == State::media)
                {
                    if (track.kind == Kind::video && stream.transferred && stream.elapsed > 0)
                        buffer.downloaded(choices_->video[choices_->selected].quality,
                                          stream.transferred, stream.elapsed);
                    stream.elapsed = 0;
                    cursor.first = false;
                    return Result::progress;
                }
                cursor.fragment = {};
                if (status == State::retry && stream.committed())
                    return Result::retry;
                if (status == State::done || status == State::lost)
                {
                    cursor.at = stream.end();
                    cursor.partial.reset();
                    if (status == State::lost)
                        return Result::lost;
                    route = 0;
                    attempted = false;
                    continue;
                }
                // Nothing from this response was accepted. Only here may
                // another BaseURL supply the same segment.
                route = cursor.next_route;
                cursor.partial.reset();
                attempted = true;
                if (route >= track.routes.size())
                    return status == State::invalid ? Result::failed : Result::retry;
            }
            const auto ref = track.next(cursor.at, maximum);
            if (!ref)
                return Result::end;
            if (route >= track.routes.size())
                break;
            const auto index = route++;
            const auto &path = track.routes[index];
            const auto resource = track.segment(*ref, index);
            // A fixed byte range still needs the complete, exact 206 reply.
            const bool progressive = (ref->parts || !path.complete) && !resource.range;
            const Time now = progressive ? limit() : cutoff;
            if (const auto delay = AvailabilityWait(path, *ref, now))
            {
                poll_us_ = std::min(poll_us_, delay);
                continue;
            }
            if (prime && !progressive)
                return Result::progress;
            attempted = true;
            const auto init = track.init(index);
            if ((!track.initialization.url.empty() || init.range) &&
                (cursor.cached.url != init.url || cursor.cached.range != init.range))
            {
                Bytes bytes;
                if (!fetch(init, 8 * 1024 * 1024, bytes))
                    continue;
                cursor.cached = init;
                cursor.init = std::move(bytes);
            }
            const bool need_key = (cursor.first || ref->start_us - cursor.at > join_tolerance) &&
                                  track.kind == Kind::video;
            if (progressive)
            {
                auto reader = std::make_unique<ChunkReader>(track, *ref, index, headers_, need_key,
                                                            mpd_.dynamic &&
                                                                period_ + 1 == mpd_.periods.size());
                if (!reader->open(now, mpd_.dynamic))
                    continue;
                cursor.partial = std::move(reader);
                cursor.next_route = route;
                continue;
            }
            Bytes media;
            const auto began = Now();
            if (!fetch(resource, 32 * 1024 * 1024, media))
                continue;
            const auto elapsed = Now() - began;
            if (!Extract(track, *ref, cursor.init, media, cursor.fragment, error))
                return Result::failed;
            if (need_key && !cursor.fragment.samples.front().independent)
            {
                error = "DASH startup requires a random access picture.";
                return Result::failed;
            }
            if (track.kind == Kind::video)
                buffer.downloaded(choices_->video[choices_->selected].quality, media.size(),
                                  elapsed);
            cursor.first = false;
            cursor.at = ref->end_us;
            return Result::progress;
        }
        if (!attempted)
            return Result::wait;
        error = "DASH segment request failed.";
        return Result::retry;
    }

    void seal(Time start)
    {
        std::lock_guard lock(buffer.mutex);
        buffer.sealed = start;
    }

    Result failVideo(Result failure)
    {
        if (video_.partial || choices_->video.size() < 2 || buffer.stop)
            return failure;
        // Do not abandon a live rendition on one late publication.
        if (produced_ && failure == Result::retry && ++missing_video_ < 3)
            return failure;
        const auto bitrate = choices_->video[choices_->selected].quality.bandwidth;
        if (produced_)
        {
            // Already buffered video still owns its original menu.
            auto lower = std::make_shared<Choices>(*choices_);
            if (!selection_.fail(*lower, &mpd_.periods[period_], video_.at))
                return failure;
            choices_ = std::move(lower);
            const auto at = video_.at;
            video_ = {};
            video_.at = at;
        }
        else
        {
            selection_.fail(*choices_);
            started_ = false;
        }
        missing_video_ = 0;
        sink_.failed(bitrate);
        if (choices_->selected == IPTV_HLS_NO_VARIANT)
            return Result::failed;
        error.clear();
        return Result::progress;
    }

    Result advance(const Period &p)
    {
        if (period_ + 1 == mpd_.periods.size())
            return mpd_.dynamic ? Result::wait : Result::end;
        // A newly advertised Period sometimes contains video only on
        // its first refresh. Keep the outgoing cursors until the next
        // pair is usable. Its final audio may still be published.
        const auto &next = mpd_.periods[period_ + 1];
        if (mpd_.dynamic &&
            (!next.select(Kind::video) || (with_audio_ && !next.select(Kind::audio))))
        {
            if (p.end_us && video_.at >= *p.end_us && (!with_audio_ || audio_.at >= *p.end_us))
                seal(p.start_us);
            return Result::wait;
        }
        seal(p.start_us);
        resume_at_.reset();
        ++period_;
        choices_ = selection_.choices(mpd_, period_);
        started_ = false;
        return Result::progress;
    }

    Result step()
    {
        auto &p = mpd_.periods[period_];
        const auto now = limit();
        const auto *video = selectedVideo(p, *choices_);
        const auto *audio = selectedAudio(*choices_);
        if (!video || (with_audio_ && !audio && mpd_.dynamic))
        {
            error = "No compatible DASH rendition within the selected quality limits.";
            return mpd_.dynamic && !joining_ ? Result::wait : Result::failed;
        }
        if (!started_)
        {
            video_ = {};
            audio_ = {};
            produced_ = false;
        }
        video = index(video, video_);
        if (!video)
        {
            error = "Invalid or unavailable DASH video index.";
            return failVideo(Result::retry);
        }
        const auto pid = selection_.preferred(*choices_);
        if (started_ && (pid != audio_pid_ || p.start_us != audio_period_))
        {
            const auto at = video_.fragment.start_us < video_.fragment.end_us
                                ? video_.fragment.start_us
                                : video_.at;
            audio_ = {};
            audio_.at = at;
            audio_pid_ = pid;
            with_audio_ = audio != nullptr;
            audio_period_ = p.start_us;
        }
        const auto *indexed_audio = index(audio, audio_);
        if (audio && !indexed_audio)
        {
            error = "Invalid or unavailable DASH audio index.";
            return Result::retry;
        }
        audio = indexed_audio;
        if (!started_ && !start(p, *video, audio, now))
        {
            if (resume_at_)
            {
                if (period_ + 1 < mpd_.periods.size() && !video->next(*resume_at_, maximum))
                    return advance(p);
                error = "No independent video after the interrupted DASH segment.";
                return mpd_.dynamic ? Result::wait : Result::failed;
            }
            error = "No common DASH start is available.";
            return mpd_.dynamic ? Result::wait : failVideo(Result::failed);
        }
        // Only advance the release cutoff after the first playable group.
        // Never use that advance to choose the initial position.
        const auto cutoff = now != maximum && buffer.playing
                                ? now - std::max<Time>(2 * second, delay(p) - 4 * second)
                                : now;
        // Open both streams before waiting for either first complete pair.
        if (with_audio_ && (!video_.partial || !audio_.partial))
        {
            for (auto *cursor : {&video_, &audio_})
            {
                const auto &t = cursor == &video_ ? *video : *audio;
                if (!cursor->partial &&
                    (t.default_parts ||
                     std::any_of(t.routes.begin(), t.routes.end(),
                                 [](const auto &route) { return !route.complete; })))
                {
                    const auto status = read(t, *cursor, cutoff, true);
                    if (status == Result::end)
                        return advance(p);
                    if (status != Result::progress)
                        return cursor == &video_ && status == Result::retry ? failVideo(status)
                                                                            : status;
                }
            }
        }
        const bool audio_first = with_audio_ && audio_.at < video_.at;
        for (unsigned i = 0; i < (with_audio_ ? 2u : 1u); ++i)
        {
            const bool sound = i == 0 ? audio_first : !audio_first;
            auto &cursor = sound ? audio_ : video_;
            const auto result = read(sound ? *audio : *video, cursor, cutoff);
            if (result == Result::end)
                return advance(p);
            if (result == Result::lost)
            {
                // Never splice an alternate response over samples already
                // submitted. Restart both tracks at the next common RAP.
                resume_at_ = cursor.at;
                video_ = {};
                audio_ = {};
                started_ = false;
                return Result::progress;
            }
            if (!sound && (result == Result::retry || result == Result::failed))
                return failVideo(result);
            if (result != Result::progress)
                return result;
            if (!sound)
                missing_video_ = 0;
        }

        Batch batch;
        auto &v = video_.fragment;
        auto &a = audio_.fragment;
        if (!TakePair(v, with_audio_ ? &a : nullptr, p.start_us, batch, p.end_us.value_or(maximum)))
        {
            // Skip the exhausted side of a gap, never the first usable pair.
            if (v.end_us <= a.start_us)
                v = {};
            else if (a.end_us <= v.start_us)
                a = {};
            else
                return Result::failed;
            return Result::progress;
        }
        joining_ = false;
        produced_ = true;
        batch.format.audio_pid = audio_pid_;
        batch.choices = choices_;
        if (mpd_.dynamic)
            reserve_ = cadence_.target(
                segment_us_, video->address == Address::numbered ? 0 : mpd_.update_us.value_or(0));
        if (!buffer.push(std::move(batch), reserve_))
            return Result::end;
        error.clear();
        return Result::progress;
    }

    // Decode only the requested audio. The video may already be many seconds
    // ahead of the screen, so fill sound from the last presented picture.
    // Keep the old samples untouched until the replacement has been validated.
    bool replaceAudio(Batch &batch, const Audio *choice, Cursor &cursor, Time from)
    {
        const auto *track = choice ? index(&choice->track, cursor) : nullptr;
        if (choice && !track)
            return false;
        std::deque<Sample> samples;
        auto format = batch.format;
        format.audio_pid = choice ? choice->pid : 0;
        format.audio_stream_type = format.audio_channels = format.audio_sample_rate = 0;
        const Time end = batch.end_us;
        std::size_t replacement_bytes = 0;
        from = std::max(batch.period_us, from);
        if (cursor.first)
            cursor.at = from;
        while (track && from < end && !buffer.stop)
        {
            if (read(*track, cursor, maximum) != Result::progress)
            {
                if (!samples.empty() && end - from <= join_tolerance)
                    break;
                return false;
            }
            auto &part = cursor.fragment;
            // A replacement track starts at the displayed frame. An open
            // segment still arrives from byte zero, possibly many chunks
            // before that frame. Keep reading it without queuing old sound.
            if (cursor.partial && part.end_us <= from)
            {
                part = {};
                continue;
            }
            if (part.start_us - from > join_tolerance || part.end_us <= from)
                return false;
            format.audio_stream_type = part.format.audio_stream_type;
            format.audio_sample_rate = part.format.audio_sample_rate;
            format.audio_channels = part.format.audio_channels;
            while (!part.samples.empty() && part.samples.front().pts_us < end)
            {
                auto &s = part.samples.front();
                part.bytes -= s.data.size();
                if (s.pts_us + s.duration_us > from)
                {
                    replacement_bytes += s.data.size();
                    if (replacement_bytes > max_queue || samples.size() >= 16384)
                        return false;
                    samples.push_back(std::move(s));
                }
                part.samples.pop_front();
            }
            from = part.start_us = std::min(end, part.end_us);
        }
        if (buffer.stop || (track && !format.audio_stream_type))
            return false;
        batch.bytes = 0;
        std::deque<Sample> merged;
        const auto take = [&](auto &queue)
        {
            batch.bytes += queue.front().data.size();
            merged.push_back(std::move(queue.front()));
            queue.pop_front();
        };
        for (auto &sample : batch.samples)
        {
            if (!sample.video)
                continue;
            while (!samples.empty() && samples.front().dts_us < sample.dts_us)
                take(samples);
            batch.bytes += sample.data.size();
            merged.push_back(std::move(sample));
        }
        while (!samples.empty())
            take(samples);
        batch.samples = std::move(merged);
        batch.format = format;
        return true;
    }

    void changeAudio()
    {
        Batch first;
        {
            std::lock_guard lock(buffer.mutex);
            first = std::move(*buffer.pending);
            buffer.pending.reset();
        }
        const auto pid = buffer.request;
        const auto *choice = first.choices->find(pid);
        const auto from = buffer.position >= first.period_us && buffer.position < first.end_us &&
                                  first.start_us - buffer.position <= max_ahead_us
                              ? buffer.position
                              : first.start_us;
        Cursor replacement;
        const auto prior_error = error;
        // A replay can be minutes behind the MPD reader. Never feed an
        // old cursor back into live ingestion. Reuse the alternate track's
        // fragment across consecutive cuts, just as for live samples.
        if (buffer.history && buffer.restore && replay_period_ == first.period_us &&
            replay_end_ == from && replay_pid_ == pid)
            replacement = std::move(replay_audio_);
        if (pid == first.format.audio_pid)
        {
            selection_.choose(choice);
            first.audio_result = 1;
        }
        else if (pid && !choice)
            first.audio_result = IPTV_STREAM_INVALID_ARGUMENT;
        else if (!replaceAudio(first, choice, replacement, from))
            first.audio_result = IPTV_STREAM_UNSUPPORTED_FORMAT;
        else if (buffer.history)
        {
            replay_audio_ = std::move(replacement);
            replay_pid_ = pid;
            replay_period_ = first.period_us;
            replay_end_ = first.end_us;
            if (!buffer.restore)
            {
                selection_.choose(choice);
                first.audio_result = 1;
            }
        }
        else
        {
            selection_.choose(choice);
            audio_ = std::move(replacement);
            audio_pid_ = pid;
            audio_period_ = first.period_us;
            with_audio_ = choice != nullptr;
            first.audio_result = 1;
            // Refill progressively. The viewer need not wait for audio for
            // the whole look-ahead window before the first new frame plays.
            std::lock_guard lock(buffer.mutex);
            while (!buffer.ready.empty())
            {
                rework_.push_front(std::move(buffer.ready.back()));
                buffer.ready.pop_back();
            }
            buffer.bytes = 0;
            buffer.done = false;
        }
        // A missing audio track normally holds back a dynamic Period
        // until it is published. Off is intentional.
        if (!pid && first.audio_result > 0)
            with_audio_ = false;
        error = prior_error;
        std::lock_guard lock(buffer.mutex);
        buffer.pending = std::move(first);
        buffer.switching = false;
    }

    void updateQueuedAudio()
    {
        auto &batch = rework_.front();
        const auto pid = selection_.preferred(*batch.choices);
        if (audio_period_ != batch.period_us || audio_pid_ != pid)
            audio_ = {};
        const auto *choice = batch.choices->find(pid);
        if (!replaceAudio(batch, choice, audio_, batch.start_us))
        {
            // A later fragment of the alternate track went missing. Its
            // original is still buffered and can continue on this timeline.
            choice = batch.choices->find(batch.format.audio_pid);
            selection_.choose(choice);
            audio_ = {};
            audio_.at = batch.end_us;
            batch.audio_result = IPTV_STREAM_UNSUPPORTED_FORMAT;
            error.clear();
        }
        audio_pid_ = batch.format.audio_pid;
        audio_period_ = batch.period_us;
        with_audio_ = audio_pid_ != 0;
        buffer.push(std::move(batch), reserve_);
        rework_.pop_front();
    }

    void run()
    {
        if (!refresh())
            return;
        Time last_progress = Now();
        unsigned failures = 0;
        bool eof = false;
        while (!buffer.stop)
        {
            if (buffer.switching)
            {
                changeAudio();
                last_progress = Now();
                continue;
            }
            if (!rework_.empty())
            {
                updateQueuedAudio();
                last_progress = Now();
                continue;
            }
            if (eof)
            {
                // The decoder may still hold several seconds of a short film.
                // Keep servicing track requests until the consumer finishes.
                {
                    std::lock_guard lock(buffer.mutex);
                    buffer.done = true;
                }
                sceKernelUsleep(5000);
                continue;
            }
            poll_us_ = 250000;
            const auto result = step();
            if (result == Result::end)
            {
                eof = true;
                continue;
            }
            if (result == Result::failed)
                return;
            const auto now = Now();
            if (result == Result::progress)
            {
                last_progress = now;
                failures = 0;
                continue;
            }
            if (result == Result::retry)
                ++failures;
            if (now - last_progress >= (joining_ ? 15 * second : recovery_timeout) ||
                (!mpd_.dynamic && failures >= 3))
            {
                if (error.empty())
                    error = "The DASH channel stopped advancing.";
                return;
            }
            const Time wake = result == Result::retry
                                  ? now + (250000LL << std::min(3u, failures - 1))
                                  : std::min(now + poll_us_, refresh_at_);
            while (!buffer.stop && !buffer.switching && Now() < wake)
                sceKernelUsleep(10000);
            const bool replay = result == Result::retry && (video_.partial || audio_.partial);
            if (!buffer.stop && !buffer.switching && !replay && mpd_.dynamic &&
                Now() >= refresh_at_)
            {
                if (!refresh())
                    refresh_at_ = Now() + 500000;
                else
                    refresh_at_ = std::max(refresh_at_, Now() + 50000);
            }
        }
    }
};
} // namespace

int Play(const char *url, const http::RequestHeaders &headers, const Sink &sink, std::string &error,
         const Options &options, std::string initial_manifest)
{
    Session session(url, headers, std::move(initial_manifest), options, sink);
    void *worker = nullptr;
    if (scePthreadCreate(&worker, nullptr, Session::produce, &session, "iptv-dash") != 0)
    {
        error = "Could not start the DASH reader.";
        return -1;
    }
    auto &buffer = session.buffer;
    bool starting = true;
    Time since = 0;
    int result = 0;
    std::shared_ptr<const Choices> published;
    std::uint32_t current_audio = UINT32_MAX;
    auto *history = sink.history;
    std::optional<Selection> preferred;
    bool fallback = false;
    Batch batch;
    for (;;)
    {
        if (sink.stopped(sink.context))
        {
            result = 1;
            break;
        }
        Transfer transfer;
        {
            std::lock_guard lock(buffer.mutex);
            transfer = buffer.transfer;
            buffer.transfer = {};
        }
        if (transfer.bytes && published &&
            SameQuality(transfer.quality, published->video[published->selected].quality))
            sink.network(sink.context, transfer.bytes, transfer.elapsed);
        if (history && history->paused)
        {
            sceKernelUsleep(5000);
            continue;
        }
        Time reset = -1;
        if (!buffer.pop(batch, starting, since, reset))
        {
            if (buffer.finished())
                break;
            sceKernelUsleep(5000);
            continue;
        }
        if (reset >= 0 && !sink.reposition(sink.context, reset))
        {
            error = "Could not reposition the DASH decoder.";
            result = -1;
            break;
        }
        sink.captions->offer(batch.choices, batch.period_us, batch.start_us, batch.end_us,
                             reset >= 0);
        if (history)
        {
            if (reset >= 0)
                fallback = false;
            if (batch.audio_result > 0)
            {
                preferred.emplace(options).choose(batch.choices->find(batch.format.audio_pid));
                fallback = false;
            }
            else if (batch.audio_result < 0 && buffer.restore)
                fallback = true;
            else if (!batch.audio_result && preferred && !fallback && !history->request)
            {
                const auto pid = preferred->preferred(*batch.choices);
                if (pid != batch.format.audio_pid &&
                    buffer.change(batch, pid, batch.start_us, true))
                    continue;
            }
        }
        if (published != batch.choices || batch.audio_result ||
            current_audio != batch.format.audio_pid)
        {
            published = batch.choices;
            current_audio = batch.format.audio_pid;
            sink.publish(sink.context, *published, current_audio, batch.audio_result);
        }
        while (!batch.samples.empty())
        {
            if (sink.stopped(sink.context))
            {
                result = 1;
                break;
            }
            if (history && history->request)
                break;
            if (history && history->paused)
            {
                sceKernelUsleep(5000);
                continue;
            }
            const auto pid = sink.request();
            if (pid != UINT32_MAX && buffer.change(batch, pid, sink.position(sink.context)))
                break;
            const auto &sample = batch.samples.front();
            if (!sink.submit(sink.context, batch.format, sample))
            {
                error = "The decoder rejected a DASH sample.";
                result = -1;
                break;
            }
            batch.bytes -= sample.data.size();
            batch.samples.pop_front();
        }
        if (result)
            break;
    }
    buffer.stop = true;
    scePthreadJoin(worker, nullptr);
    if (result == 0 && !session.error.empty())
    {
        error = std::move(session.error);
        return -1;
    }
    return result;
}
} // namespace iptv::dash
