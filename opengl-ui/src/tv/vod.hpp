// ProsperoTV - Provider movies, series and episodes, using compact catalog storage.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_catalog.h"
#include "iptv_store.h"
#include "iptv_http.h"
#include "iptv_xtream.h"
#include "tv/library.hpp"
#include "tv/source_hosts.hpp"
#include "tv/status_codes.hpp"
#include "tv/workers.hpp"
#include <atomic>
#include <string>
#include <map>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>

namespace ptv
{
enum class VodKind
{
    movies,
    series,
    episodes
};
struct VodDetails
{
    std::string plot, cast, genre, year, rating, poster;
    bool complete = false;
    std::uint32_t place = kNoPlace; // in its list, for details still to be written there
    static constexpr std::uint32_t kNoPlace = 0xffffffffu;
};
using VodMetadata = std::unordered_map<std::string, VodDetails>;
// Fills a new list's details from those not yet saved, then those known, within the size limit.
// Stops as soon as `cancelled`: who deletes the list waits for this.
void merge_vod_details(VodMetadata &metadata, std::size_t &bytes, const VodMetadata &unsaved,
                       const std::function<const VodDetails *(const std::string &)> &known,
                       const std::function<bool()> &cancelled);
// Adds or replaces these titles' details in a saved list; their place, or `position` without
// one, is where in the list to look for a title first. Titles the list does not hold are left out.
bool save_vod_metadata(const std::string &path, const VodMetadata &metadata,
                       std::size_t position = 0, const iptv::StoreControl *control = nullptr);
VodMetadata load_vod_metadata(const std::string &path, const iptv::Catalog &catalog,
                              const iptv::StoreControl *control = nullptr);
// A list's titles per category, adult ones apart: the On Demand menu counts from this.
struct VodSummary
{
    struct Category
    {
        std::string name;
        unsigned titles = 0, adult = 0;
    };
    std::vector<Category> categories;
    unsigned titles = 0;
    std::uint64_t saved_unix = 0, source_id = 0;
    bool valid = false;
};
VodSummary vod_summary(const iptv::Catalog &catalog, std::uint64_t saved_unix);
// The list, its details and its summary as one file, in place of the old one only when whole.
// The old one may be read until before_swap, which waits for whoever does.
bool save_vod_list(const std::string &path, const iptv::Catalog &catalog,
                   const VodMetadata &metadata, const VodSummary &summary,
                   const iptv::StoreControl *control = nullptr, iptv::StoreReport *report = nullptr,
                   const std::function<bool()> &before_swap = {});
inline bool save_vod_list(const std::string &path, const iptv::Catalog &catalog,
                          const VodMetadata &metadata)
{
    return save_vod_list(path, catalog, metadata, vod_summary(catalog, 0));
}
VodSummary load_vod_summary(const std::string &path, const iptv::StoreControl *control = nullptr);
std::vector<std::string> vod_genres(std::string_view genres);
// Past the limit (the catalog's default, or `limit` if smaller) the first titles are kept.
bool load_vod(const iptv::XtreamCredentials &account, VodKind kind, std::string_view series,
              iptv::Catalog *catalog, const iptv::http::RequestControl *control, std::string *error,
              VodMetadata *metadata = nullptr, const iptv::http::RequestHeaders *headers = nullptr,
              bool *truncated = nullptr, std::size_t limit = 0, std::uint64_t source_id = 0,
              HostRoutes *routes = nullptr, std::int64_t source_row = 0,
              std::atomic<unsigned> *progress = nullptr);

// What a list that is asked for but not started waits for.
enum class VodWait
{
    download, // another list
    stopping, // a download let go that has not ended yet
    saving,   // one let go while it saves its list
    channels,
    guide
};
// The file of a source's on-demand list, named after its channel list's.
std::string vod_cache_file(const std::string &cache, VodKind kind, std::string_view series = {});
// A list on disk by its library's own download, or one whose save was ended early.
struct SavedVodList
{
    VodKind kind = VodKind::movies;
    std::uint64_t source_id = 0;
    unsigned titles = 0;
    std::string path{};
};
// Lists whose download was ended before it was saved, by file, and how often in a row.
using InterruptedLists = std::map<std::string, unsigned>;
struct VodJob;
// A download that brings a long list: Model::admit lets it in only while no other library's is
// on its way.
bool vod_needs_idle_lists(const jobs::Job &job);

// Shares the app's network time with live-list and programme-guide downloads. Its work runs as
// jobs, which the Model's admission lets in (Model::admit); on its own, poll(can_download) does.
class VodLibrary
{
  public:
    VodLibrary();
    ~VodLibrary();
    VodLibrary(const VodLibrary &) = delete;
    VodLibrary &operator=(const VodLibrary &) = delete;
    // fingerprint: stored identity (0 derives it); source_row: library row (0 for none).
    void configure(iptv::XtreamCredentials account, std::string cache, RefreshSchedule schedule,
                   std::string user_agent = {}, std::string referrer = {},
                   std::string extra_headers = {}, std::uint64_t fingerprint = 0,
                   std::int64_t source_row = 0);
    void configure_playlist(const iptv::Catalog *playlist);
    // Shared with the other workers and outliving them all (the Model's); null does without.
    // A list in `interrupted` is due, however new its saved copy.
    void set_shared(HostRoutes *routes, CacheGate *gate, jobs::Scheduler *jobs,
                    const InterruptedLists *interrupted = nullptr)
    {
        interrupted_ = interrupted;
        routes_ = routes;
        gate_ = gate;
        jobs_ = jobs;
    }
    // The class of its list downloads, for their rank: Home's, On Demand's or a search's.
    void set_job_class(jobs::JobClass job_class)
    {
        job_class_ = job_class;
    }
    jobs::JobClass job_class() const
    {
        return job_class_;
    }
    void set_routes(HostRoutes *routes)
    {
        routes_ = routes;
    }
    // `reload` reads the saved list again; a list on its way is newer and is kept.
    void configure_like(const VodLibrary &source, bool reload = false);
    std::size_t find_series(std::string_view series, std::uint64_t source) const;
    void playlist_updated();
    // When the live list was saved: an Xtream list saved before it is due again.
    void set_catalog_saved(std::uint64_t unix)
    {
        catalog_saved_ = unix;
    }
    // This kind's list was saved again: drop the parked copy and reread the held one.
    void invalidate(VodKind kind);
    // No long list is on its way in another library. While one is, none is parked here.
    void set_others_idle(bool idle)
    {
        others_idle_ = idle;
        if (!idle)
            drop_parked();
    }
    void drop_parked();
    // Long lists on their way to this library or from it to the disk, and those it holds.
    unsigned lists_coming() const;
    unsigned lists_held() const;
    // Frees the held and parked lists; the next select reads the cache again.
    void release();
    // Room for another source's list: all is let go and nothing is read or asked for, but what is
    // chosen, then or meanwhile, is remembered. take_back() chooses it again, if `again`.
    void set_aside();
    void take_back(bool again = true);
    bool aside() const
    {
        return aside_.has_value();
    }
    // The lists downloaded and saved since last asked, those let go while saving included.
    std::vector<SavedVodList> take_saved();
    // The lists whose save interrupt() ended.
    std::vector<SavedVodList> take_interrupted();
    // The list itself, read from its cache on the worker (loading() until in place).
    void select(VodKind kind, std::string series = {}, bool force = false);
    // The counts only: the summary from the cache, or a download that leaves just that.
    void select_counts(VodKind kind, bool force = false);
    // Takes in what ended and queues what is due: a title's details ahead of a list. Shared
    // jobs are let in by the Model's admission.
    void poll();
    // On its own: can_fetch, the network is free, for one title's details and for episodes,
    // which are few; can_download, no other long list is in memory either.
    void poll(bool can_download, bool can_fetch = true);
    // Lets go of whatever is on its way, without waiting for it: see retiring().
    void stop();
    // Ends reads and saves of files whose name begins so, half done as they are; the old file
    // stays. For closing and deleting: whatever else lets go of a save lets it finish.
    void interrupt(const std::string &prefix = {});
    // stop() and interrupt(), and waits until no worker of this library is left.
    void shutdown();
    // Waits for nothing: true once every worker let go before is gone.
    bool settle_retired();
    const VodSummary &summary() const
    {
        return summary_;
    }
    bool loading() const;
    const VodDetails &details(std::string_view id) const;
    // When the provider added a movie or show (Unix seconds), kept in the row's otherwise
    // unused source_line so a large list costs nothing more; 0 when the provider did not say.
    std::uint32_t added(unsigned index) const;
    void request_details(unsigned index);
    // The saved list file of one kind for this library's source.
    std::string cache_file(VodKind kind) const;
    // A playlist's films, and its shows as the Series list groups them.
    static void playlist_counts(const iptv::Catalog &playlist, unsigned *movies, unsigned *shows);
    bool available() const
    {
        return playlist_ != nullptr || iptv::ValidateXtreamCredentials(account_);
    }
    // Something still wanted is on its way.
    bool busy() const
    {
        return job_ || read_ || detail_ || load_pending_;
    }
    // A worker let go is still finishing: at most one on the network, and one read of a file.
    // No long list is downloaded here before all have.
    bool retiring() const
    {
        return !retired_.empty();
    }
    // What the download let go is doing, for whoever waits for it.
    VodWait retired_wait() const;
    // A worker of this library, wanted or let go, has the app's network time. A save has not,
    // nor one queued.
    bool on_network() const;
    // The list chosen now is being downloaded.
    bool downloading() const;
    // True too while its download or details wait in the queue: asked for until let in.
    bool requested() const
    {
        return requested_ || !wanted_id_.empty();
    }
    // The list itself is asked for, whatever is wanted besides.
    bool list_requested() const
    {
        return requested_;
    }
    // The details of this title are on their way (asked for, or being downloaded).
    bool details_loading(std::string_view id) const;
    bool loaded() const
    {
        return loaded_;
    }
    const iptv::Catalog &catalog() const
    {
        return catalog_;
    }
    // What to say now. Progress is in the text alone: it never changes revision().
    StatusLine<VodStatus> status_line() const;
    // worded in status_text.cpp; moves to the presenter in L3
    std::string status() const;
    void set_wait(VodWait wait)
    {
        wait_ = wait;
    }
    unsigned revision() const
    {
        return revision_;
    }
    VodKind kind() const
    {
        return kind_;
    }
    const std::string &series() const
    {
        return series_;
    }
    bool east_asian() const
    {
        return east_asian_;
    }
    bool korean() const
    {
        return korean_;
    }

  private:
    friend struct VodJob;
    struct Standalone;
    jobs::Scheduler &jobs();
    bool freeing() const;
    void put_away(std::shared_ptr<VodJob> &&job);
    std::string file() const;
    std::uint64_t source_id() const;
    void note_scripts();
    void settle_status(bool force);
    bool same_source(const VodLibrary &other) const;
    // Copies of everything a job for the list chosen now reads.
    void prepare(VodJob &job) const;
    // A read or a flush, started at once.
    void launch(int what);
    // A download or details (VodJob::What), queued until admitted; begin() makes its copies.
    void queue(int what);
    void unqueue();
    bool begin(VodJob &job);
    bool drop_unstarted(std::shared_ptr<VodJob> &slot);
    void start_load();
    void start_download(VodJob &job);
    void start_details(VodJob &job);
    void start_flush();
    void retire(std::shared_ptr<VodJob> &slot);
    void reap(std::shared_ptr<VodJob> job);
    void take_finished();
    void finish_read(VodJob &job);
    void finish_download(VodJob &job);
    void finish_details(VodJob &job);
    void adopt(VodJob &job);
    void note_saved(const VodJob &job);
    void apply_details(VodJob &job);
    void drop_details();
    void drop_list();
    VodMetadata pending_details() const;
    void dispose(iptv::Catalog &&catalog);
    void dispose(std::shared_ptr<const VodMetadata> &&metadata);

    // The list last left for another; dropped when a download starts.
    struct Parked
    {
        std::string key;
        VodKind kind = VodKind::movies;
        iptv::Catalog catalog;
        std::shared_ptr<const VodMetadata> metadata;
        VodMetadata newer;
        std::size_t metadata_bytes = 0;
        VodSummary summary;
        std::uint64_t saved = 0;
        bool truncated = false, east_asian = false, korean = false;
    };
    Parked parked_;
    struct Choice
    {
        VodKind kind = VodKind::movies;
        std::string series{};
        bool light = false, force = false, made = false;
    };
    void choose_later(VodKind kind, const std::string &series, bool light, bool force);
    std::optional<Choice> aside_; // while set aside
    // A scheduler of its own when no Model shares one; before the jobs, so it outlives them.
    std::unique_ptr<Standalone> own_;
    // At work for the list chosen now: its download, the read of its saved copy, which may go
    // on beside it, and one title's details; and those let go. A job owns all it touches; the
    // frame loop looks at its results only once it has ended. queued_: a download or details
    // waiting to be let in, with nothing copied yet.
    std::shared_ptr<VodJob> job_, read_, detail_, queued_;
    std::vector<std::shared_ptr<VodJob>> retired_;
    std::vector<SavedVodList> saved_lists_, interrupted_lists_;
    const InterruptedLists *interrupted_ = nullptr;
    HostRoutes *routes_ = nullptr;
    CacheGate *gate_ = nullptr;
    jobs::Scheduler *jobs_ = nullptr; // the Model's
    jobs::JobClass job_class_ = jobs::JobClass::on_demand;
    iptv::XtreamCredentials account_;
    std::uint64_t fingerprint_ = 0;
    std::int64_t source_row_ = 0;
    const iptv::Catalog *playlist_ = nullptr;
    std::string cache_, series_, key_, user_agent_, referrer_, extra_headers_;
    StatusLine<VodStatus> status_;
    RefreshSchedule schedule_ = RefreshSchedule::daily;
    VodKind kind_ = VodKind::movies;
    VodWait wait_ = VodWait::download;
    iptv::Catalog catalog_;
    // As read or downloaded, shared with the jobs and never changed; newer_ goes over it.
    std::shared_ptr<const VodMetadata> metadata_;
    VodMetadata newer_;
    std::size_t metadata_bytes_ = 0;
    VodSummary summary_;
    // Fetched details not in the saved list yet, per list file: a save of the list had it, or
    // the write failed. Written once that save ends, or with the next one.
    std::unordered_map<std::string, VodMetadata> unsaved_;
    bool flush_due_ = false, others_idle_ = true;
    // The details asked for last, fetched as soon as nothing else is downloading.
    std::string wanted_id_, wanted_provider_id_;
    iptv::XtreamCredentials wanted_account_;
    std::uint64_t saved_ = 0, catalog_saved_ = 0;
    unsigned revision_ = 0;
    // light_: the counts alone are kept when a list arrives.
    bool light_ = false, stale_ = false, load_pending_ = false, force_after_load_ = false;
    bool requested_ = false, loaded_ = false, truncated_ = false;
    // The download failed while the saved list was still being read: that one is used as it is.
    bool download_failed_ = false;
    bool east_asian_ = false, korean_ = false;
};
} // namespace ptv
