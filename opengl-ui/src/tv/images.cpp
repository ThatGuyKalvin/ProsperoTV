// ProsperoTV - A small cache of textures for the pictures in view.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/images.hpp"
#include "tv/art_decode.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"

#include <algorithm>
#include <memory>
#include <utility>

namespace ptv
{
struct ImageCache::Job final : jobs::Job
{
    Job(std::string url, std::string fetch_url, bool skip_rewrite, ArtRole role,
        std::shared_ptr<ArtFetcher> fetcher, std::uint64_t generation)
        : jobs::Job(jobs::JobClass::image), url(std::move(url)), fetch_url(std::move(fetch_url)),
          skip_rewrite(skip_rewrite), role(role), fetcher(std::move(fetcher)),
          generation(generation)
    {
    }
    const std::string url, fetch_url; // asked for; fetched first
    const bool skip_rewrite;
    const ArtRole role;
    const std::shared_ptr<ArtFetcher> fetcher;
    const std::uint64_t generation;
    // Read once ended. decodes[i]: attempt i's decode, cancelled when it was not decoded.
    std::vector<ArtAttempt> attempts;
    std::vector<FetchClass> decodes;
    ImagePixels pixels;
    void fetch_and_decode(std::vector<std::uint8_t> &bytes)
    {
        decodes.resize(attempts.size(), FetchClass::cancelled);
        if (attempts.back().fetch.cls != FetchClass::ok || cancelled())
            return;
        DecodedArt art;
        decodes.back() = decode_art(bytes, role, &art, nullptr, {[this] { return cancelled(); }});
        bytes = {};
        pixels = std::move(art.pixels); // 3m keeps the facts, fill and backdrop
    }
    void run() override
    {
        std::vector<std::uint8_t> bytes;
        attempts = fetch_art(*fetcher, url, fetch_url, skip_rewrite, &bytes, kArtJpegCap,
                             &request());
        fetch_and_decode(bytes);
        // Too large, or not decoding: the header still tries the row's size once.
        const auto &last = attempts.back();
        const bool big = last.fetch.cls == FetchClass::too_large ||
                         decodes.back() == FetchClass::too_large ||
                         decodes.back() == FetchClass::decode_failed;
        const auto smaller = big ? art_smaller_url(last.url, role) : std::string();
        if (smaller.empty() || cancelled() ||
            std::any_of(attempts.begin(), attempts.end(),
                        [&](const ArtAttempt &attempt) { return attempt.url == smaller; }))
            return;
        attempts.push_back(
            {smaller, fetch_image(*fetcher, smaller.c_str(), &bytes, kArtJpegCap, &request())});
        fetch_and_decode(bytes);
    }
    void release_results() override
    {
        attempts = {};
        decodes = {};
        pixels = {};
    }
};

ImageCache::ImageCache() = default;
ImageCache::~ImageCache()
{
    clear();
    if (job_)
        jobs().dispose(std::exchange(job_, {}), true);
    if (own_)
    {
        const jobs::AllowBlocking teardown("~ImageCache");
        own_.reset();
    }
}
jobs::Scheduler &ImageCache::jobs()
{
    if (jobs_)
        return *jobs_;
    if (!own_)
        own_ = std::make_unique<jobs::Scheduler>(nullptr);
    return *own_;
}
void ImageCache::configure(Upload upload, Release release, jobs::Scheduler *jobs)
{
    clear();
    upload_ = std::move(upload);
    release_ = std::move(release);
    if (jobs != nullptr)
        jobs_ = jobs;
}
// The fetch is let go: it ends on its own thread, and nothing it made is uploaded. Until it has
// ended it stays in job_, so the next fetch waits for it.
void ImageCache::clear()
{
    ++generation_;
    if (job_)
    {
        jobs().cancel(job_);
        if (job_->ended())
            jobs().dispose(std::exchange(job_, {}), true);
    }
    for (const auto &[url, entry] : entries_)
        if (entry.texture.id != 0 && release_)
            release_(entry.texture.id);
    entries_.clear();
}
ImageTexture ImageCache::find(std::string_view url) const
{
    const auto found = entries_.find(std::string(url));
    return found == entries_.end() ? ImageTexture{} : found->second.texture;
}
void ImageCache::finish(Job &job, std::uint64_t now)
{
    if (job.attempts.empty())
        return;
    for (std::size_t i = 0; i < job.attempts.size(); ++i)
    {
        const auto &attempt = job.attempts[i];
        const auto decoded = i < job.decodes.size() ? job.decodes[i] : FetchClass::cancelled;
        if (attempt.fetch.cls != FetchClass::ok || decoded == FetchClass::cancelled)
            failures_.record(attempt.url, attempt.fetch, now);
        else if (decoded == FetchClass::too_large)
            failures_.record(attempt.url, FetchClass::too_large, now);
        else if (decoded != FetchClass::ok)
        {
            // With no Content-Length a cut-short body looks the same: once, that is transient.
            const auto *before = failures_.find(attempt.url);
            const bool again = before && before->cls == FetchClass::transient;
            failures_.record(attempt.url,
                             attempt.fetch.sized || again ? FetchClass::decode_failed
                                                          : FetchClass::transient,
                             now);
        }
    }
    const auto &last = job.attempts.back();
    if (last.fetch.cls != FetchClass::ok || job.decodes.size() != job.attempts.size() ||
        job.decodes.back() != FetchClass::ok || job.pixels.rgba.empty())
        return;
    failures_.forget(last.url);
    if (!entries_.contains(job.url) && entries_.size() >= kCacheSize)
    {
        // Only a picture out of view makes room; with none, this one waits for its next turn.
        const auto oldest =
            std::min_element(entries_.begin(), entries_.end(), [](const auto &a, const auto &b)
                             { return a.second.used < b.second.used; });
        if (oldest->second.used == tick_)
            return;
        release_(oldest->second.texture.id);
        entries_.erase(oldest);
    }
    auto &entry = entries_[job.url];
    entry.texture = {upload_(job.pixels), job.pixels.width, job.pixels.height};
    entry.used = tick_;
}
void ImageCache::update(const std::vector<ArtWant> &wants)
{
    if (!upload_ || !release_)
        return;
    const auto now = platform::unix_time();
    if (job_ && job_->ended())
    {
        auto job = std::exchange(job_, {});
        if (job->generation == generation_ && !job->let_go()) // cut by close(): not tried
            finish(*job, now);
        jobs().dispose(std::move(job), true);
    }
    ++tick_;
    for (const auto &want : wants)
        if (const auto found = entries_.find(want.url); found != entries_.end())
            found->second.used = tick_;
    if (job_)
    {
        if (job_->generation == generation_ &&
            std::none_of(wants.begin(), wants.end(),
                         [&](const ArtWant &want) { return want.url == job_->url; }))
        {
            ++generation_;
            jobs().cancel(job_);
        }
        return;
    }
    if (!jobs().admits(jobs::JobClass::image))
        return; // closed or held (storage): tried again once open
    if (now < held_until_)
        return;
    for (const auto &want : wants)
    {
        const auto &url = want.url;
        if (url.empty() || url.size() > iptv::http::kMaxUrlBytes ||
            !iptv::http::IsSupportedPlaylistUrl(url.c_str()))
            continue;
        const auto found = entries_.find(url);
        if (found != entries_.end() && found->second.texture.id != 0)
            continue;
        // A rewrite known to be missing goes straight to the original's own entry.
        auto fetch_url = art_fetch_url(url, want.role);
        // A header still that failed at its size asks for the row's meanwhile; a missing one
        // goes back to the address asked for (below).
        if (const auto failed = failures_.blocked(fetch_url, now);
            failed && *failed != FetchClass::not_found)
            if (auto smaller = art_smaller_url(fetch_url, want.role); !smaller.empty())
                fetch_url = std::move(smaller);
        bool skip_rewrite = false;
        if (fetch_url != url)
        {
            const auto rewrite = failures_.blocked(fetch_url, now);
            if (rewrite && *rewrite != FetchClass::not_found)
                continue;
            skip_rewrite = rewrite.has_value();
        }
        if ((skip_rewrite || fetch_url == url) && failures_.blocked(url, now))
            continue;
        // Full with every picture in view: nothing could make room for this one.
        if (found == entries_.end() && entries_.size() >= kCacheSize &&
            std::all_of(entries_.begin(), entries_.end(),
                        [&](const auto &entry) { return entry.second.used == tick_; }))
            return;
        auto job = std::make_shared<Job>(url, std::move(fetch_url), skip_rewrite, want.role,
                                         fetcher_, generation_);
        auto &scheduler = jobs();
        scheduler.submit(job);
        scheduler.admit_now(job);
        if (!job->running() && !job->ended())
        {
            scheduler.cancel(job); // not let in: nothing starts for a second
            held_until_ = now + 1;
        }
        if (job->ended() && !job->ran())
            scheduler.dispose(std::move(job), true);
        else
            job_ = std::move(job);
        return;
    }
}
} // namespace ptv
