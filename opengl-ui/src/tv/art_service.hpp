// ProsperoTV - The pictures in view: art jobs on the scheduler, textures within a budget.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/art_decode.hpp"
#include "tv/art_fetch.hpp"
#include "tv/art_pixels.hpp"
#include "tv/art_port.hpp"
#include "tv/art_url.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ptv
{
namespace jobs
{
class Scheduler;
}

// A picture asked for by its address, grouped under that address; or under `grp`, with
// `fallback` tried after it (an episode's still, then its series' poster).
struct ArtWant
{
    ArtWant(std::string url, ArtRole role = ArtRole::logo,
            ArtPriority priority = ArtPriority::visible)
        : url(std::move(url)), role(role), priority(priority)
    {
    }
    ArtWant(const char *url, ArtRole role = ArtRole::logo) : ArtWant(std::string(url), role)
    {
    }
    std::string url;
    ArtRole role;
    ArtPriority priority;
    std::string grp, fallback; // empty grp: the url
    const std::string &group() const
    {
        return grp.empty() ? url : grp;
    }
};

// An episode's group: its own picture, then the series poster. The same wherever the episode
// is sorted, and a new group when either address changes. With no picture of its own, the
// poster's group, shared by every such episode; with no poster, its own picture's.
std::string episode_group(std::string_view id, std::string_view own, std::string_view fallback);
// The want for a group from episode_group(), or for a plain address.
ArtWant group_want(std::string_view group, ArtRole role, ArtPriority priority);

// One address that may show a group's picture. L3 has one, the item's own (4k ranks more).
struct ArtCandidate
{
    std::string url;
    std::uint64_t source_fp = 0;
    std::uint32_t source_pos = 0, provider_pos = 0;
    bool tmdb = false;
};
struct ArtRequest
{
    std::string grp;
    ArtRole role = ArtRole::logo;
    std::span<const ArtCandidate> candidates;
    ArtPriority priority = ArtPriority::visible;
};
struct ArtState
{
    enum class Kind : std::uint8_t
    {
        waiting, // a skeleton: on its way, or not asked for
        ok,
        missing, // every candidate failed and waits out its failure
    };
    Kind kind = Kind::waiting;
    ImageTexture texture, fill, backdrop; // fill and backdrop: 0 when the picture has none
    ArtFacts facts;
    unsigned candidate = 0; // which of the request's candidates it is
    // Arrived after its tile was first shown waiting: fades in from then. 0: shown at once.
    std::uint64_t fade_from_us = 0;
};

// Lives in UiSession, so it outlives each App. Each picture is one art job: its candidates in
// order, each fetched, decoded to the role's box and given its facts there; the UI thread only
// uploads. At most kJobs jobs not let go, and kLiveJobs alive with those let go; a request that
// leaves the wanted set is let go, never waited for. A job holds its own slot, the fetcher and
// the port, never this. Textures and the pixels kept for after playback stay within the
// budget: a picture may push out only pictures of lower priority (focused, visible, prefetch,
// then not wanted), their kept pixels first; with none, it waits. UI thread.
// Memory, worst case about 120 MiB: kBudgetBytes, and about 70 MiB reserved in flight. In use
// about 45 MiB.
class ArtService
{
  public:
    static constexpr std::size_t kBudgetBytes = 48u * 1024u * 1024u;
    // The pixels of the wanted pictures, kept for after playback, within the budget: older ones
    // of the same rank make way, but a prefetch gets none when full. Room for the largest
    // wanted window, so each picture has its copy as it comes into view; suspend() keeps only
    // those in view.
    static constexpr std::size_t kKeepBytes = 18u * 1024u * 1024u;
    // VOD's 5 x 2 posters: the row behind, the view and the page ahead.
    static constexpr std::size_t kKeepWindow = 30;
    static constexpr unsigned kJobs = 3, kLiveJobs = 4; // jobs::kArtJobs, jobs::kArtLiveJobs
    // The largest picture a job makes: a poster (300 x 450) with its fill and backdrop.
    static constexpr std::size_t kArtOutputBytes =
        (300u * 450u + 2u * std::size_t(kArtSmallBox.width) * kArtSmallBox.height) * 4u;
    // What each job may hold: a download at its cap, libjpeg's working memory (a PNG's, its
    // 4 MiB picture and libpng's, is less) and what it makes. Reserved as it starts, until it
    // ends.
    static constexpr std::size_t kJobReserveBytes = kArtJpegCap + kArtJpegMemory + kArtOutputBytes;
    // No job starts past it (about 70 MiB): let-go jobs count until they end.
    static constexpr std::size_t kInFlightBytes = kLiveJobs * kJobReserveBytes;
    static constexpr unsigned kUploadsPerFrame = 2;
    static constexpr std::size_t kUploadBytesPerFrame = 1100u * 1024u;
    // Pictures kept across playback go back faster: the 10 posters in view in four frames.
    static constexpr unsigned kRestoresPerFrame = 4;
    static constexpr std::size_t kRestoreBytesPerFrame = 2200u * 1024u;
    // A failed upload (texture 0) is tried again from its pixels after this, never refetched.
    static constexpr std::uint64_t kUploadRetryUs = 1000000;
    static_assert(kKeepBytes >=
                      kKeepWindow *
                          (300u * 450u + std::size_t(kArtSmallBox.width) * kArtSmallBox.height) *
                          4u,
                  "every poster of the window keeps its copy");
    static_assert(kKeepBytes < kBudgetBytes);
    using Upload = std::function<std::uint32_t(const ImagePixels &)>;
    using Release = std::function<void(std::uint32_t)>;

    explicit ArtService(std::size_t budget = kBudgetBytes, std::size_t in_flight = kInFlightBytes);
    ~ArtService();
    ArtService(const ArtService &) = delete;
    ArtService &operator=(const ArtService &) = delete;

    // Null: memory only.
    void set_port(std::shared_ptr<ArtDiskPort> port);
    // An App's: uploads the pixels suspend() kept, focused first. Null jobs: a
    // scheduler of its own (tests), which ~ArtService waits for.
    void resume(Upload upload, Release release, jobs::Scheduler *jobs = nullptr);
    // App teardown: lets every job go without waiting, releases every texture, keeps the pixels
    // of the pictures in view and closes the idle connections. Nothing is asked for until
    // resume().
    void suspend();
    // Each frame: what is in view and the page ahead, nothing else.
    void want(std::span<const ArtRequest> requests);
    void want_each(const std::vector<ArtWant> &wants);
    ArtState state(std::string_view grp, ArtRole role) const;
    ImageTexture find(std::string_view grp, ArtRole role) const
    {
        return state(grp, role).texture;
    }
    const NegativeCache &failures() const
    {
        return failures_;
    }
    // Forgets every picture (not the failures).
    void clear();
    // Textures, kept pixels, pictures waiting to upload and what the jobs hold.
    std::size_t bytes() const;
    std::size_t texture_bytes() const
    {
        return texture_bytes_;
    }
    std::size_t kept_bytes() const
    {
        return kept_bytes_;
    }

    struct Job;
    struct Slot;
    struct Plan;
    using Fails = std::vector<ArtFailure>;

  private:
    struct Entry
    {
        ImageTexture texture, fill, backdrop;
        ArtFacts facts;
        std::size_t bytes = 0; // the three textures
        DecodedArt kept;       // pixels kept while wanted
        std::size_t kept_bytes = 0;
        std::uint64_t used = 0, kept_at = 0; // ticks
        std::uint64_t retry_us = 0;          // a failed upload: not before (monotonic)
        int rank = kUnwanted;                // rank_of() its request
        unsigned candidate = 0;
        std::uint64_t fade_from_us = 0;
    };
    static constexpr int kUnwanted = 3;
    struct Wanted
    {
        ArtRole role;
        ArtPriority priority;
        std::vector<ArtCandidate> candidates;
    };
    struct Flight
    {
        std::string key;
        std::shared_ptr<Job> job;
    };
    struct Ready
    {
        std::string key;
        DecodedArt art;
        unsigned candidate = 0;
    };
    jobs::Scheduler &jobs();
    void collect(std::uint64_t now);
    void finish(const std::string &key, const Job &job, std::uint64_t now);
    void upload();
    void start(std::uint64_t now);
    std::vector<Plan> plans(const Wanted &wanted, std::uint64_t now);
    // Budget for `need` bytes more, from what ranks below `rank`: kept pixels first, then
    // textures. Only checks unless `apply`.
    bool room(std::size_t need, int rank, const std::string &except, bool apply);
    // kKeepBytes for `size` more, from kept pixels ranked below, then older ones of `rank`
    // (not prefetch), never ones still to go back up.
    bool keep_room(std::size_t size, int rank, const std::string &except, bool apply);
    bool room_possible(int rank) const;
    // A job ranked below `rank` stopped, to make way: false when there is none.
    bool make_way(int rank);
    void release(Entry &entry);
    void drop_kept(Entry &entry);
    void let_go_all();

    const std::size_t budget_, in_flight_cap_;
    jobs::Scheduler *jobs_ = nullptr;
    std::unique_ptr<jobs::Scheduler> own_;
    Upload upload_;
    Release release_;
    std::shared_ptr<ArtFetcher> fetcher_ = std::make_shared<ArtFetcher>();
    std::shared_ptr<ArtDiskPort> port_ = std::make_shared<NullArtPort>();
    std::shared_ptr<std::atomic<std::size_t>> in_flight_ =
        std::make_shared<std::atomic<std::size_t>>(0);
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_map<std::string, Wanted> wanted_;
    std::vector<std::string> order_; // wanted_, by priority
    std::unordered_set<std::string> missing_;
    // The tick each picture in view was first wanted without a texture: one that comes later
    // fades in.
    std::unordered_map<std::string, std::uint64_t> seen_;
    std::vector<Flight> flights_;
    std::vector<Ready> ready_;
    NegativeCache failures_;
    // Failures to keep on disk, written by the next job; the newest kPendingFails.
    static constexpr std::size_t kPendingFails = 256;
    Fails pending_fails_;
    std::size_t texture_bytes_ = 0, kept_bytes_ = 0;
    std::uint64_t tick_ = 0, generation_ = 0, held_until_us_ = 0;
};
} // namespace ptv
