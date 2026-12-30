// ProsperoTV - Preview lifetime, frame mailbox and bounded colour conversion.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/preview.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

namespace ptv
{
bool preview_pixels(const iptv_native_picture_t &p, ImagePixels *pixels, unsigned max_width)
{
    if (!max_width || max_width > 960 || !pixels || !p.data || !p.width || !p.height ||
        p.width > 3840 || p.height > 2160 || p.pitch < p.width || p.pitch > 4096 || (p.pitch & 1) ||
        p.surface_height < p.height || p.surface_height > 2304 ||
        (p.bit_depth != 8 && p.bit_depth != 10))
        return false;
    const unsigned component = p.bit_depth == 10 ? 2 : 1;
    const std::size_t luma = std::size_t(p.pitch) * p.surface_height;
    const std::size_t needed =
        (luma + std::size_t(p.pitch) * ((p.surface_height + 1) / 2)) * component;
    if (p.bytes < needed)
        return false;
    const float scale =
        std::min({1.0f, float(max_width) / p.width, (max_width * 9.0f / 16) / p.height});
    pixels->width = std::max(1, static_cast<int>(p.width * scale));
    pixels->height = std::max(1, static_cast<int>(p.height * scale));
    pixels->rgba.resize(std::size_t(pixels->width) * pixels->height * 4);
    const auto *source = static_cast<const std::uint8_t *>(p.data);
    const auto sample = [&](std::size_t offset) -> int
    {
        if (component == 1)
            return source[offset];
        // VideoDec2 returns low-aligned ten-bit words, unlike standard P010.
        return (unsigned(source[offset * 2]) | (unsigned(source[offset * 2 + 1]) << 8)) & 1023u;
    };
    const auto byte = [](int value)
    { return static_cast<std::uint8_t>(std::clamp(value, 0, 255)); };
    for (int y = 0; y < pixels->height; ++y)
    {
        const unsigned sy = unsigned(y) * p.height / unsigned(pixels->height);
        for (int x = 0; x < pixels->width; ++x)
        {
            const unsigned sx = unsigned(x) * p.width / unsigned(pixels->width);
            const int raw_y = sample(std::size_t(sy) * p.pitch + sx);
            const std::size_t uv = luma + std::size_t(sy / 2) * p.pitch + (sx & ~1u);
            const int raw_u = sample(uv), raw_v = sample(uv + 1);
            auto *out = pixels->rgba.data() + (std::size_t(y) * pixels->width + x) * 4;
            if (component == 2 && (iptv_color_is_hdr10(p.color) || iptv_color_is_hlg(p.color)))
            {
                const float y = float(raw_y - 64) / 876, cb = float(raw_u - 512) / 896,
                            cr = float(raw_v - 512) / 896;
                const auto convert =
                    iptv_color_is_hlg(p.color) ? iptv_color_hlg_to_srgb : iptv_color_pq_to_srgb;
                convert(y + 1.4746f * cr, y - .164553f * cb - .571353f * cr, y + 1.8814f * cb, out);
                out[3] = 255;
                continue;
            }
            const unsigned shift = component == 2 ? 2 : 0;
            const int yy = (raw_y >> shift) - 16, u = (raw_u >> shift) - 128,
                      v = (raw_v >> shift) - 128;
            // Broadcast HD uses limited-range BT.709; SD uses BT.601.
            const bool hd = p.width >= 1280 || p.height > 576;
            out[0] = byte((298 * yy + (hd ? 459 : 409) * v + 128) >> 8);
            out[1] = byte((298 * yy - (hd ? 55 : 100) * u - (hd ? 136 : 208) * v + 128) >> 8);
            out[2] = byte((298 * yy + (hd ? 541 : 516) * u + 128) >> 8);
            out[3] = 255;
        }
    }
    return true;
}

struct LivePreview::Job final : jobs::Job
{
    Job(PlayRequest request, std::shared_ptr<PreviewAudio> audio, bool multiview,
        std::uint64_t generation)
        : jobs::Job(jobs::JobClass::preview), play(std::move(request)), audio(std::move(audio)),
          multiview(multiview), generation(generation)
    {
    }
    const PlayRequest play;
    const std::shared_ptr<PreviewAudio> audio;
    const bool multiview;
    const std::uint64_t generation;
    // The mailbox: the worker fills it while ready is false, update() empties it.
    std::atomic<bool> ready{false};
    ImagePixels pending;
    void run() override;
    void release_results() override
    {
        pending = {};
    }
};
void LivePreview::Job::run()
{
    struct Receiver
    {
        Job &job;
        std::chrono::steady_clock::time_point previous{};
    } receiver{*this};
    const Resource decoder(*this);
    platform::preview(
        play, request(),
        [](void *self, const iptv_native_picture_t *picture)
        {
            auto &r = *static_cast<Receiver *>(self);
            auto &job = r.job;
            const auto now = std::chrono::steady_clock::now();
            if (job.cancelled() || job.ready.load(std::memory_order_acquire) ||
                now - r.previous < std::chrono::milliseconds(job.multiview ? 33 : 80))
                return;
            if (preview_pixels(*picture, &job.pending, job.multiview ? 960 : 640))
            {
                r.previous = now;
                job.ready.store(true, std::memory_order_release);
                (void)job.checkpoint(jobs::point::frame);
            }
        },
        &receiver, audio.get());
}

LivePreview::LivePreview() = default;
LivePreview::~LivePreview()
{
    clear();
    if (job_)
        jobs().dispose(std::exchange(job_, {}), true);
    if (own_)
    {
        const jobs::AllowBlocking teardown("~LivePreview");
        own_.reset();
    }
}
jobs::Scheduler &LivePreview::jobs()
{
    if (jobs_)
        return *jobs_;
    if (!own_)
        own_ = std::make_unique<jobs::Scheduler>(nullptr);
    return *own_;
}
void LivePreview::configure(Upload upload, ImageCache::Release release, bool multiview,
                            std::function<bool()> permit_start, jobs::Scheduler *jobs)
{
    clear();
    upload_ = std::move(upload);
    release_ = std::move(release);
    multiview_ = multiview;
    permit_start_ = std::move(permit_start);
    if (jobs != nullptr)
        jobs_ = jobs;
}
bool LivePreview::running() const
{
    return job_ && !job_->ended() && !job_->let_go();
}
void LivePreview::release_texture()
{
    if (texture_.id && release_)
        release_(texture_.id);
    texture_ = {};
}
// Its frames are no longer this generation's; it ends on its own thread.
void LivePreview::let_go()
{
    ++generation_;
    stopped_ = true;
    if (audio_)
        audio_->requested.store(false);
    if (job_)
        jobs().cancel(job_);
}
void LivePreview::request_stop()
{
    audible_ = false;
    let_go();
}
void LivePreview::set_audio(bool audible)
{
    audible_ = audible;
    if (audio_ && running())
        audio_->requested.store(audible);
}
ImageTexture LivePreview::find(std::string_view channel) const
{
    return wanted_ && wanted_->channel_id == channel && playing_ == channel && !stopped_
               ? texture_
               : ImageTexture{};
}
void LivePreview::update(std::optional<PlayRequest> request, float dt)
{
    if (!upload_)
        return;
    const bool changed =
        wanted_.has_value() != request.has_value() ||
        (wanted_ &&
         (wanted_->channel_id != request->channel_id || wanted_->source_id != request->source_id ||
          wanted_->urls != request->urls || wanted_->user_agent != request->user_agent ||
          wanted_->referrer != request->referrer ||
          wanted_->extra_headers != request->extra_headers ||
          wanted_->authorization != request->authorization ||
          wanted_->credential_origin != request->credential_origin ||
          wanted_->portal_command != request->portal_command));
    if (changed)
    {
        let_go();
        wanted_ = std::move(request);
        delay_ = 0;
        attempted_ = false;
        release_texture();
    }
    if (job_ && job_->generation == generation_ && !job_->let_go() &&
        job_->ready.load(std::memory_order_acquire))
    {
        if (texture_.width != job_->pending.width || texture_.height != job_->pending.height)
            release_texture();
        texture_ = {upload_(texture_.id, job_->pending), job_->pending.width,
                    job_->pending.height};
        job_->ready.store(false, std::memory_order_release);
    }
    if (job_ && job_->ended())
        jobs().dispose(std::exchange(job_, {}), true);
    delay_ += std::max(0.0f, dt);
    // Closed or held (storage): tried again once open.
    if (!job_ && wanted_ && !attempted_ && delay_ >= (multiview_ ? 0.0f : 1.2f) &&
        jobs().admits(jobs::JobClass::preview) && decoder_free())
    {
        attempted_ = true;
        if (permit_start_ && !permit_start_())
            return;
        // The preview in the large television is heard as well as seen; in a
        // mosaic the screen says which tile has the sound.
        if (!multiview_)
            audible_ = true;
        audio_ = std::make_shared<PreviewAudio>();
        audio_->requested.store(audible_);
        playing_ = wanted_->channel_id;
        stopped_ = false;
        auto job = std::make_shared<Job>(*wanted_, audio_, multiview_, generation_);
        auto &scheduler = jobs();
        scheduler.submit(job);
        scheduler.admit_now(job);
        if (!job->running() && !job->ended())
            scheduler.cancel(job); // held back (storage): not started, and not left queued
        if (job->ended() && !job->ran())
        {
            scheduler.dispose(std::move(job), true);
            return;
        }
        job_ = std::move(job);
    }
}
// No other preview's decoder let go, and no source check's, is still open: until then a start
// waits, and is tried on a later frame.
bool LivePreview::decoder_free()
{
    const auto view = jobs().view();
    using jobs::JobClass;
    return view.stopping(JobClass::preview) + view.running(JobClass::source_check) +
               view.stopping(JobClass::source_check) ==
           0;
}
// One let go that has not ended stays in job_: the next start waits for it.
void LivePreview::clear()
{
    request_stop();
    if (job_ && job_->ended())
        jobs().dispose(std::exchange(job_, {}), true);
    wanted_.reset();
    playing_.clear();
    attempted_ = false;
    delay_ = 0;
    audio_.reset();
    release_texture();
}
} // namespace ptv
