// ProsperoTV - Bounded, asynchronous channel artwork.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/art_fetch.hpp"
#include "tv/art_url.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ptv
{
struct ImagePixels
{
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};
// PNG and JPEG, at most 2 MiB compressed and 1024 x 1024 decoded. The
// returned picture fits within 256 x 256, retaining its aspect ratio.
bool decode_image(std::span<const std::uint8_t> bytes, ImagePixels *image);

struct ImageTexture
{
    std::uint32_t id = 0;
    int width = 0, height = 0;
};

namespace jobs
{
class Scheduler;
}
// A picture a screen shows, and where.
struct ArtWant
{
    ArtWant(std::string url, ArtRole role = ArtRole::logo) : url(std::move(url)), role(role)
    {
    }
    ArtWant(const char *url, ArtRole role = ArtRole::logo) : ArtWant(std::string(url), role)
    {
    }
    std::string url;
    ArtRole role;
};

// One fetch at a time, as an image job: nothing here waits for it. A picture is uploaded only
// in update(), and only from the job of this generation. A TMDB picture is fetched at its role's
// size (art_url.hpp) and kept under the address the screen asked for; failures wait as their
// class says (NegativeCache).
class ImageCache
{
  public:
    using Upload = std::function<std::uint32_t(const ImagePixels &)>;
    using Release = std::function<void(std::uint32_t)>;
    ImageCache();
    ~ImageCache();
    ImageCache(const ImageCache &) = delete;
    ImageCache &operator=(const ImageCache &) = delete;
    // Null jobs: a scheduler of its own (tests), which ~ImageCache waits for.
    void configure(Upload upload, Release release, jobs::Scheduler *jobs = nullptr);
    // Called on the renderer thread. Only these visible pictures are fetched;
    // the first is the focused one, so its large picture comes first.
    void update(const std::vector<ArtWant> &wants);
    ImageTexture find(std::string_view url) const;
    const NegativeCache &failures() const
    {
        return failures_;
    }
    void clear();
    struct Job;

  private:
    struct Entry
    {
        ImageTexture texture;
        std::uint64_t used = 0;
    };
    void finish(Job &job, std::uint64_t now);
    jobs::Scheduler &jobs();
    jobs::Scheduler *jobs_ = nullptr;
    std::unique_ptr<jobs::Scheduler> own_;
    Upload upload_;
    Release release_;
    std::unordered_map<std::string, Entry> entries_;
    NegativeCache failures_;
    std::shared_ptr<ArtFetcher> fetcher_ = std::make_shared<ArtFetcher>();
    std::uint64_t tick_ = 0, generation_ = 0, held_until_ = 0;
    // Let go but not ended: the next fetch waits for it.
    std::shared_ptr<Job> job_;
};
} // namespace ptv
