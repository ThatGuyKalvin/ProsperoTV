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
void LivePreview::configure(Upload upload, ArtService::Release release, bool multiview,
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
