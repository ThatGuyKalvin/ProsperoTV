// ProsperoTV - Optional DASH text delivery on the displayed video clock.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include "iptv_dash_internal.h"

#include <algorithm>
#include <mutex>
#include <time.h>

extern "C" int sceKernelUsleep(std::uint32_t);
extern "C" int scePthreadCreate(void **, const void *, void *(*)(void *), void *, const char *);
extern "C" int scePthreadJoin(void *, void **);
extern "C" void tv_http_set_interrupt(bool (*)(void *), void *);

namespace iptv::dash
{
namespace
{
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t max_text_bytes = 2 * 1024 * 1024;
constexpr Time lookahead = 15 * second;

Time Now()
{
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * second + now.tv_nsec / 1000;
}

struct Window
{
    std::shared_ptr<const Choices> choices;
    Time period, first, end;
};
} // namespace

struct CaptionReader::Worker
{
    http::RequestHeaders headers;
    Subtitles &output;
    const std::atomic<Time> &clock;
    std::uint32_t preferred;
    void *thread = nullptr;
    std::atomic<bool> stop{false};
    std::atomic<bool> repositioning{false};
    std::mutex mutex;
    std::deque<Window> windows;

    // Only the text worker owns the cursor, media and decoder input.
    Subtitles::Selection request{};
    std::shared_ptr<const Choices> current;
    Time period = -1, cursor = 0, retry_at = 0, deadline = 0;
    std::optional<Track> indexed;
    Bytes init;
    Resource cached;
    std::string document_url;
    std::vector<TextCue> cues;
    std::size_t next = 0;
    unsigned failures = 0;

    Worker(const http::RequestHeaders &headers, Subtitles &output, const std::atomic<Time> &clock,
           std::uint32_t restore)
        : headers(headers), output(output), clock(clock), preferred(restore),
          request(output.selection())
    {
    }

    bool cancelled() const
    {
        return stop || repositioning || output.selection() != request || Now() >= deadline;
    }

    void reset(Time at)
    {
        cursor = at;
        retry_at = 0;
        failures = 0;
        indexed.reset();
        cached = {};
        document_url.clear();
        init.clear();
        cues.clear();
        next = 0;
    }

    // Publishing a future Period while the hardware is still presenting
    // the previous one would discard its final cues and change the menu early.
    Window active(Time &position)
    {
        std::lock_guard lock(mutex);
        position = clock.load(std::memory_order_relaxed);
        if (repositioning.exchange(false))
        {
            output.reset_timeline();
            period = -1;
        }
        while (windows.size() > 1 && windows[1].period <= position)
            windows.pop_front();
        return windows.front();
    }

    void publish(const Window &w, Time position)
    {
        const auto last = output.selection();
        if (last.revision != request.revision)
            preferred = last.id;
        bool format_changed = false;
        if (w.choices != current)
        {
            if (current && last.id)
            {
                const auto kind = [&](const Choices &menu)
                {
                    for (const auto &item : menu.captions)
                        if (item.info.id == last.id)
                            return std::optional<Kind>(item.track.kind);
                    return std::optional<Kind>{};
                };
                // The same language can move between WebVTT and TTML
                // without a new Period. Discard the previous file cursor.
                format_changed = kind(*current) != kind(*w.choices);
            }
            if (format_changed || (period >= 0 && period != w.period))
                output.reset_timeline();
            const auto &captions = w.choices->captions;
            // An MPD refresh normally changes only segment addresses. Leave
            // the decoder and retained packets alone when the list matches.
            if (!current ||
                !std::equal(captions.begin(), captions.end(), current->captions.begin(),
                            current->captions.end(),
                            [](const Caption &a, const Caption &b) { return a.info == b.info; }))
            {
                std::vector<SubtitleTrack> tracks;
                for (const auto &item : captions)
                {
                    SubtitleTrack track;
                    track.info = item.info;
                    tracks.push_back(std::move(track));
                }
                output.set_tracks(std::move(tracks));
            }
            current = w.choices;
            const auto state = output.selection();
            if (preferred && !state.id && last.revision == state.revision)
                (void)output.select(preferred);
        }
        const auto selection = output.selection();
        if (selection.revision != last.revision)
            preferred = selection.id;
        if (format_changed || period != w.period || selection != request)
        {
            period = w.period;
            request = selection;
            reset(position);
        }
    }

    SubtitleError download(const Track &track, const Segment &ref)
    {
        bool malformed = false;
        for (std::size_t route = 0; route < track.routes.size() && !cancelled(); ++route)
        {
            if ((track.kind == Kind::mp4_webvtt || track.kind == Kind::mp4_ttml) &&
                (!track.initialization.url.empty() || track.initialization.range))
            {
                auto resource = track.init(route);
                if (resource.url != cached.url || resource.range != cached.range)
                {
                    Bytes bytes;
                    if (!Fetch(headers, stop, resource, max_index_bytes, bytes))
                        continue;
                    cached = std::move(resource);
                    init = std::move(bytes);
                }
            }
            else
            {
                cached = {};
                init.clear();
            }
            Bytes media;
            if (cancelled() || !Fetch(headers, stop, track.segment(ref, route), max_text_bytes,
                                      media, &document_url))
                continue;
            const auto extract = track.ttml() ? ExtractTtml : ExtractWebVtt;
            if (extract(track, ref, init, media, cues))
                return SubtitleError::none;
            malformed = true;
        }
        return malformed ? SubtitleError::malformed : SubtitleError::unavailable;
    }

    void failed(SubtitleError error, Time end)
    {
        if (stop || output.selection() != request)
            return;
        output.report_error(request, error);
        // Retry a late publication once, then move on to the next segment.
        if (error == SubtitleError::unavailable && failures == 0)
        {
            ++failures;
            retry_at = Now() + 500000;
        }
        else
        {
            cursor = end;
            failures = 0;
            retry_at = 0;
        }
    }

    void deliverTtml(TextCue &cue)
    {
        SubtitleCue ready;
        ready.start_us = cue.start_us;
        ready.end_us = cue.end_us;
        ready.text = std::move(cue.text);
        if (cue.image)
        {
            const auto &image = *cue.image;
            Bytes downloaded;
            if (!image.png)
            {
                // Referenced PNGs follow the subtitle's final HTTP base. XML
                // itself has no network access or external entity resolver.
                const auto url = Resolve(document_url, image.url);
                deadline = Now() + 4 * second;
                if (url.empty() ||
                    http::RequestOrigin(url.c_str()) != http::RequestOrigin(document_url.c_str()) ||
                    cancelled() || !Fetch(headers, stop, {url, {}}, max_text_bytes, downloaded))
                    return output.report_error(request, SubtitleError::unavailable);
            }
            if (!RenderImage(image, image.png ? *image.png : downloaded, ready))
                return output.report_error(request, SubtitleError::malformed);
        }
        output.push_cue(request, std::move(ready));
    }

    void tick()
    {
        Time now;
        const auto w = active(now);
        if (now < 0)
            now = w.first;
        publish(w, now);
        if (!request.id || Now() < retry_at)
            return;
        const auto &list = current->captions;
        const auto found = std::find_if(list.begin(), list.end(),
                                        [&](const Caption &t) { return t.info.id == request.id; });
        if (found == list.end())
            return;

        // Retain a whole sidecar here, but only send the imminent cues to
        // the bounded shared subtitle queue.
        const auto until = std::min(maximum - lookahead, now) + lookahead;
        while (next < cues.size() && cues[next].end_us <= now)
            ++next;
        for (unsigned n = 0; next < cues.size() && n < 128; ++n)
        {
            auto &cue = cues[next];
            if (cue.start_us >= until || repositioning || output.selection() != request)
                return;
            if (cue.image && cue.start_us - now > 4 * second)
                return;
            if (found->track.ttml() && cue.end_us > now)
                deliverTtml(cue);
            else if (cue.end_us > now)
                output.push(request.id, reinterpret_cast<const std::uint8_t *>(cue.text.data()),
                            cue.text.size(), cue.start_us, cue.end_us - cue.start_us);
            ++next;
            if (cue.image)
                break;
        }
        if (next < cues.size())
            return;
        next = 0;
        cues.clear();
        const auto limit = current->dynamic ? std::min(w.end, until) : until;
        cursor = std::max(cursor, now);
        if (cursor >= limit || cursor == maximum)
            return;
        deadline = Now() + 4 * second;
        const Track *track = &found->track;
        if (track->address == Address::base)
        {
            if (!indexed)
            {
                Bytes bytes;
                Time size = -1;
                auto copy = *track;
                if (!Fetch(headers, stop, track->index_resource(), max_index_bytes, bytes, nullptr,
                           &size))
                    return failed(SubtitleError::unavailable, maximum);
                if (!copy.attach_sidx(bytes, size))
                    return failed(SubtitleError::malformed, maximum);
                indexed = std::move(copy);
            }
            track = &*indexed;
        }
        const auto ref = track->next(cursor, limit);
        if (!ref)
            return;
        const auto result = download(*track, *ref);
        if (result != SubtitleError::none)
            return failed(result, ref->end_us);
        cursor = ref->end_us;
        failures = 0;
        retry_at = 0;
        output.report_error(request, SubtitleError::none);
    }

    static void *run(void *self)
    {
        auto &worker = *static_cast<Worker *>(self);
        tv_http_set_interrupt([](void *context)
                              { return static_cast<Worker *>(context)->cancelled(); }, self);
        while (!worker.stop)
        {
            worker.tick();
            sceKernelUsleep(20000);
        }
        tv_http_set_interrupt(nullptr, nullptr);
        return nullptr;
    }
};

CaptionReader::CaptionReader(const http::RequestHeaders &headers, Subtitles &output,
                             const std::atomic<Time> &position, std::uint32_t restore)
    : worker_(std::make_unique<Worker>(headers, output, position, restore))
{
}

CaptionReader::~CaptionReader()
{
    if (!worker_->thread)
        return;
    worker_->stop = true;
    scePthreadJoin(worker_->thread, nullptr);
}

void CaptionReader::offer(std::shared_ptr<const Choices> choices, Time period, Time first, Time end,
                          bool reposition)
{
    auto &w = *worker_;
    const bool has_text = !choices->captions.empty();
    if (!reposition && !w.thread && !has_text && !w.windows.empty())
        return;
    {
        std::lock_guard lock(w.mutex);
        if (reposition)
        {
            w.windows.clear();
            w.repositioning = true;
        }
        if (!w.windows.empty() && w.windows.back().period == period)
        {
            w.windows.back().choices = std::move(choices);
            w.windows.back().end = std::max(end, w.windows.back().end);
        }
        else
        {
            if (w.windows.size() == 64)
                w.windows.pop_front();
            w.windows.push_back({std::move(choices), period, first, end});
        }
    }
    if (has_text && !w.thread &&
        scePthreadCreate(&w.thread, nullptr, Worker::run, &w, "iptv-dash-text") != 0)
        w.thread = nullptr;
}
} // namespace iptv::dash
