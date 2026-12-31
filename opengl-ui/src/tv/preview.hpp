// ProsperoTV - A delayed, muted picture in the channel's television.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/art_service.hpp"
#include "tv/play_request.hpp"
#include "tv/preview_decode.hpp"
#include "iptv_native_backend.h"
#include <atomic>
#include <memory>
#include <optional>
#include <string>

namespace ptv
{
struct PreviewAudio
{
    std::atomic<bool> requested{false}, active{false}, failed{false};
    // One audible preview across all mosaics, including an in-flight port open.
    bool claim()
    {
        PreviewAudio *previous = nullptr;
        return owner_.compare_exchange_strong(previous, this) || previous == this;
    }
    void release()
    {
        active.store(false);
        PreviewAudio *previous = this;
        owner_.compare_exchange_strong(previous, nullptr);
    }

  private:
    inline static std::atomic<PreviewAudio *> owner_{nullptr};
};

namespace jobs
{
class Scheduler;
}
// One preview at a time, as a preview job (a decoder): nothing here waits for it. A frame
// reaches the screen only through update(), and only from the job of this generation.
class LivePreview
{
  public:
    using Upload = std::function<std::uint32_t(std::uint32_t, const ImagePixels &)>;
    LivePreview();
    ~LivePreview();
    LivePreview(const LivePreview &) = delete;
    LivePreview &operator=(const LivePreview &) = delete;
    // Null jobs: a scheduler of its own (tests), which ~LivePreview waits for.
    void configure(Upload upload, ArtService::Release release, bool multiview = false,
                   std::function<bool()> permit_start = {}, jobs::Scheduler *jobs = nullptr);
    bool running() const;
    void update(std::optional<PlayRequest> request, float dt);
    ImageTexture find(std::string_view channel) const;
    // Lets the job go; it ends on its own thread, and the next start waits for it.
    void clear();
    void request_stop();
    void set_audio(bool audible);
    bool audio_active() const
    {
        return audio_ && audio_->active.load();
    }
    bool audio_failed() const
    {
        return audio_ && audio_->failed.load();
    }
    bool finished() const
    {
        return attempted_ && !job_;
    }
    struct Job;

  private:
    jobs::Scheduler &jobs();
    bool decoder_free();
    void let_go();
    void release_texture();
    jobs::Scheduler *jobs_ = nullptr;
    std::unique_ptr<jobs::Scheduler> own_;
    std::function<bool()> permit_start_;
    Upload upload_;
    ArtService::Release release_;
    ImageTexture texture_;
    std::optional<PlayRequest> wanted_;
    std::string playing_; // the channel job_ shows
    float delay_ = 0;
    bool attempted_ = false, audible_ = false, stopped_ = false;
    // Let go but not ended: the next one waits for it.
    std::shared_ptr<Job> job_;
    std::shared_ptr<PreviewAudio> audio_; // job_'s, kept once it ended
    std::uint64_t generation_ = 0;
    bool multiview_ = false;
};
} // namespace ptv
