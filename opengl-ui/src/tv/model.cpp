// ProsperoTV - The app without its screens: sources, catalog, filters, favorites.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "iptv_origin.h"
#include "tv/usb_playlist.hpp"
#include "tv/category_path.hpp"

#include "iptv_ime.h"
#include "iptv_store.h"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/local_tv.hpp"
#include "tv/stream_sniff.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>

namespace ptv
{

namespace
{

// The first source slot once held a third-party list; it is now the place of
// no source at all, kept so the numbers of the others and their saved data stay.
constexpr std::uint64_t kBuiltInSourceId = UINT64_C(0x4e4f4e45);
constexpr std::size_t kCatalogThreadStackBytes = 4u * 1024u * 1024u;
// An address that is not a playlist can send anything for as long as it likes:
// this much with not one channel in it, and the download is given up.
constexpr std::size_t kPlaylistProbeBytes = 1024u * 1024u;
// What a channel is to its user, in one byte beside the index's.
constexpr std::uint8_t kFavoriteMark = 0x01;
constexpr std::uint8_t kRecentMark = 0x02;

constexpr unsigned kCustom = static_cast<unsigned>(iptv::SourceKind::Custom);
constexpr unsigned kXtream = static_cast<unsigned>(iptv::SourceKind::Xtream);

const char *source_name(iptv::SourceKind source)
{
    switch (source)
    {
    case iptv::SourceKind::Custom:
        return tr("your playlist");
    case iptv::SourceKind::Xtream:
        return tr("your Xtream account");
    case iptv::SourceKind::Portal:
        return tr("your MAC-code portal");
    case iptv::SourceKind::HDHomeRun:
        return tr("your HDHomeRun tuner");
    case iptv::SourceKind::Tvheadend:
        return tr("your Tvheadend server");
    case iptv::SourceKind::BuiltIn:
        break;
    }
    return tr("no source");
}

bool valid_credential(const char *value)
{
    if (value == nullptr || *value == '\0')
        return false;
    const std::size_t bytes = std::strlen(value);
    if (bytes > iptv::kMaxXtreamCredentialBytes)
        return false;
    for (std::size_t index = 0; index < bytes; ++index)
    {
        const unsigned char byte = static_cast<unsigned char>(value[index]);
        if (byte < 0x20u || byte == 0x7fu)
            return false;
    }
    return true;
}

// `quality` is the channel's picture size, as its index has it.
bool matches_query(const iptv::ChannelView &channel, std::string_view query, unsigned quality)
{
    if (query.empty())
        return true;
    if (contains_nocase(channel.name, query) ||
        (channel.tvg_name != channel.name && contains_nocase(channel.tvg_name, query)) ||
        contains_nocase(channel.tvg_id, query) || contains_nocase(channel.group_title, query) ||
        contains_nocase(channel.tvg_country, query) || contains_nocase(channel.tvg_language, query))
        return true;
    for (const std::string_view group : channel.alternate_group_titles)
        if (contains_nocase(group, query))
            return true;
    // "hd", "1080p" and the like find the channels of that size.
    switch (quality)
    {
    case kQualitySd:
        return contains_nocase("SD 480P 576P", query);
    case kQualityHd:
        return contains_nocase("HD 720P", query);
    case kQualityFullHd:
        return contains_nocase("FULL HD FHD 1080P", query);
    case kQualityUhd:
        return contains_nocase("4K UHD 2160P", query);
    default:
        return false;
    }
}

// Why a download failed, in words a person can act on.
std::string fetch_problem(iptv::http::Status network, const iptv::http::FetchResult &fetch,
                          bool account, iptv::XtreamStatus account_status,
                          const std::string &account_message, std::size_t skipped)
{
    using iptv::http::Status;
    if (network != Status::ok)
        return tr("The console could not start its network connection.");
    if (account && account_status != iptv::XtreamStatus::ok)
    {
        std::string text = iptv::XtreamStatusDescription(account_status);
        if (!account_message.empty())
            text += ": " + account_message.substr(0, 96);
        return text + ".";
    }
    char text[160];
    switch (fetch.status)
    {
    case Status::ok:
        std::snprintf(text, sizeof(text),
                      tr("The playlist has no channels that can be played (%u entries skipped)."),
                      static_cast<unsigned>(skipped));
        return text;
    case Status::http_status_error:
        std::snprintf(text, sizeof(text), tr("The server answered with error %d."),
                      fetch.http_status);
        return text;
    case Status::deadline_exceeded:
        return tr("The server took too long to answer.");
    case Status::response_too_large:
        return tr("The channel list is larger than this app can load.");
    case Status::unsupported_url:
    case Status::invalid_argument:
        return tr("The address is not one this app can open.");
    case Status::redirect_error:
        return tr("The server sent the app in a circle.");
    case Status::cancelled:
        return tr("The download was stopped.");
    default:
        std::snprintf(text, sizeof(text), tr("The server could not be reached (code %d)."),
                      fetch.native_error);
        return text;
    }
}

} // namespace

Model::Model(std::string data_dir, std::string cache_dir)
    : data_dir_(std::move(data_dir)), cache_dir_(std::move(cache_dir))
{
    if (cache_dir_.empty())
        cache_dir_ = data_dir_;
    health_.fill(SourceHealth::empty);
    for (auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        library->set_shared(&routes_, &cache_gate_, &disposer_, &interrupted_saves_);
}

Model::~Model()
{
    const jobs::AllowBlocking teardown("~Model");
    release_workers();
    wait_for_workers();
    jobs_.shutdown();
}

void Model::shutdown()
{
    jobs_.shutdown();
}

std::string Model::path(const char *name) const
{
    return data_dir_ + "/" + name;
}

std::string Model::source_cache_path(std::int64_t id) const
{
    return cache_dir_ + "/prosperotv-source-" + std::to_string(id) + ".sqlite3";
}

std::string Model::cache_path(iptv::SourceKind source) const
{
    if (selected_source_id_ > 3)
        return source_cache_path(selected_source_id_);
    switch (source)
    {
    case iptv::SourceKind::Custom:
        return cache_dir_ + "/prosperotv-custom-catalog.sqlite3";
    case iptv::SourceKind::Xtream:
        return cache_dir_ + "/prosperotv-xtream-catalog.sqlite3";
    case iptv::SourceKind::Portal:
        return cache_dir_ + "/prosperotv-source-4.sqlite3";
    case iptv::SourceKind::HDHomeRun:
    case iptv::SourceKind::Tvheadend:
        return source_cache_path(selected_source_id_);
    case iptv::SourceKind::BuiltIn:
        break;
    }
    return cache_dir_ + "/prosperotv-catalog.sqlite3";
}

std::uint64_t Model::source_id(iptv::SourceKind source) const
{
    // The stored identity; the formula only serves when the library could not open.
    if (const auto *saved = saved_source(selected_source_id_);
        saved && saved->kind == static_cast<int>(source) && saved->fingerprint)
        return saved->fingerprint;
    switch (source)
    {
    case iptv::SourceKind::Custom:
        return iptv::CustomSourceId(custom_url_);
    case iptv::SourceKind::Xtream:
        return iptv::XtreamSourceId(xtream_);
    case iptv::SourceKind::Portal:
        return portal_source_id(portal_);
    case iptv::SourceKind::HDHomeRun:
    case iptv::SourceKind::Tvheadend:
        return local_tv_source_id(local_source_);
    case iptv::SourceKind::BuiltIn:
        break;
    }
    return kBuiltInSourceId;
}

const char *Model::group_name(Group group)
{
    static constexpr const char *names[kGroupCount] = {
        "All", "Favorites", "Recent", "News", "Sports", "Kids", "Recently added", "Most watched"};
    return names[static_cast<unsigned>(group)];
}

bool Model::xtream_ready() const
{
    return iptv::ValidateXtreamCredentials(xtream_);
}

bool Model::is_set_up(iptv::SourceKind source) const
{
    switch (source)
    {
    case iptv::SourceKind::Custom:
        return !custom_url_.empty();
    case iptv::SourceKind::Xtream:
        return xtream_ready();
    case iptv::SourceKind::Portal:
        return !portal_.url.empty() && !portal_.mac.empty();
    case iptv::SourceKind::HDHomeRun:
    case iptv::SourceKind::Tvheadend:
        return !local_source_.url.empty() && valid_source(local_source_);
    case iptv::SourceKind::BuiltIn:
        break;
    }
    return false;
}

void Model::set_status(std::string label, Level level)
{
    status_ = std::move(label);
    level_ = level;
}

void Model::set_source_text(std::string title, std::string detail)
{
    source_title_ = std::move(title);
    source_detail_ = std::move(detail);
}

void Model::notify(Level level, std::string title, std::string body)
{
    // The interface shows a few at a time; a burst keeps its newest.
    if (notices_.size() >= 8)
        notices_.erase(notices_.begin());
    notices_.push_back({level, std::move(title), std::move(body), 0.0f});
}

void Model::announce(Level level, std::string title, std::string body, float seconds)
{
    notify(level, std::move(title), std::move(body));
    notices_.back().seconds = seconds;
}

std::vector<Notice> Model::take_notices()
{
    return std::exchange(notices_, {});
}

// ---- one menu session ------------------------------------------------------

bool Model::open()
{
    const bool first = !opened_once_;
    opened_once_ = true;

    account_form_ = {};
    account_step_ = AccountStep::none;
    account_prompt_pending_ = false;
    refresh_queued_ = false;
    refresh_done_.store(false, std::memory_order_relaxed);
    stop_requested_.store(false, std::memory_order_relaxed);
    pending_account_ = iptv::XtreamStatus::ok;
    pending_account_info_ = {};
    pending_account_message_.clear();
    play_requested_ = false;
    play_request_ = {};
    catalog_failed_ = false;
    catalog_error_.clear();

    if (!programme_jobs_.open(path("prosperotv-programmes.sqlite3")))
        notify(Level::error, "Programme schedules could not be opened");
    if (first)
    {
        if (!parental_.load(path("prosperotv-parental-v1.txt")))
            notify(Level::error, tr("Parental settings could not be read"),
                   tr("Playback is locked until the profile settings are recovered."));
        health_.fill(SourceHealth::empty);
        std::string saved_url;
        if (iptv::LoadCustomSourceUrl(path("iptv-custom-source-v1.txt"), &saved_url) ==
            iptv::SourceStateStatus::ok)
        {
            custom_url_ = std::move(saved_url);
            health_[kCustom] = SourceHealth::saved;
        }
        if (iptv::LoadXtreamCredentials(path("prosperotv-xtream-v1.txt"), &xtream_) ==
            iptv::XtreamStatus::ok)
            health_[kXtream] = SourceHealth::saved;
        else
            xtream_ = {};

        active_source_ = iptv::SourceKind::BuiltIn;
        iptv::SourceKind saved = iptv::SourceKind::BuiltIn;
        if (iptv::LoadActiveSource(path("iptv-active-source-v1.txt"), &saved) ==
                iptv::SourceStateStatus::ok &&
            is_set_up(saved))
            active_source_ = saved;

        (void)iptv::LoadUserState(path("iptv-favorites-v1.bin"), path("iptv-history-v1.bin"),
                                  &user_);
        load_library();
        load_cache();
    }
    else if (catalog_loaded_)
    {
        // The catalog is still in memory: only what the last channel changed
        // is read again.
        {
            const jobs::KnownStall known("Model::open reads");
            const jobs::DiskScope disk(jobs::Disk::bulk, "LoadPlaybackResults");
            (void)iptv::LoadPlaybackResults(path("prosperotv-playback-history.sqlite3"),
                                            catalog_.source_id, &catalog_);
        }
        load_source_checks();
        mark_visibility();
        mark_lists();
        recount_groups();
        rebuild_visible();
    }
    else
    {
        load_cache();
    }

    keyboard_ready_ = iptv_ime_init();

    if (!is_set_up(active_source_))
    {
        set_status(tr("No source"), Level::ready);
        set_source_text(tr("No channels yet"), tr("Add a playlist or account on the Sources tab."));
        return true;
    }
    const bool fresh = !refresh_needed();
    if (catalog_loaded_)
    {
        set_status(tr("Saved copy"), Level::ready);
        set_source_text(tr("Showing the copy saved on this console"),
                        fresh ? tr("It is up to date. Press Options to download it again.")
                              : tr("A newer copy is being downloaded in the background."));
    }
    else
    {
        set_status(tr("Loading"), Level::busy);
        set_source_text(tr("Downloading the channel list"),
                        tr("Nothing is saved on this console yet. This happens once."));
    }
    if (!fresh)
        refresh();
    return true;
}

void Model::close()
{
    const jobs::KnownStall known("Model::close");
    cancel_source_check();
    (void)viewing_tick(false);
    clear_pin();
    const auto started = platform::monotonic_us();
    std::vector<VodKind> unfinished;
    if (vod_refetching_ >= 0)
        unfinished.push_back(static_cast<VodKind>(vod_refetching_));
    for (const auto *library : {&vod_, &search_movies_, &search_shows_})
        if ((library->downloading() || library->list_requested()) &&
            library->kind() != VodKind::episodes &&
            std::find(unfinished.begin(), unfinished.end(), library->kind()) == unfinished.end())
            unfinished.push_back(library->kind());
    saved_closing_ = {};
    release_workers();
    wait_for_workers();
    requeue_interrupted(std::move(unfinished));
    stop_requested_.store(true, std::memory_order_release);
    if (keyboard_ready_)
    {
        iptv_ime_shutdown();
        keyboard_ready_ = false;
    }
    while (refresh_thread_ != nullptr && !refresh_done_.load(std::memory_order_acquire))
    {
        platform::network_cancel(this);
        platform::sleep_ms(10);
    }
    while (refresh_thread_ != nullptr && !join_refresh())
        platform::sleep_ms(10);
    diag::log("[stall] workers joined for closing in %u ms",
              static_cast<unsigned>((platform::monotonic_us() - started) / 1000u));
    if (health_[static_cast<unsigned>(active_source_)] == SourceHealth::refreshing)
        health_[static_cast<unsigned>(active_source_)] =
            catalog_loaded_ ? SourceHealth::cached : SourceHealth::saved;
    refresh_queued_ = false;
    refresh_done_.store(false, std::memory_order_relaxed);
    stop_requested_.store(false, std::memory_order_relaxed);
    refresh_count_.store(0, std::memory_order_relaxed);
    pending_catalog_ = {};
    pending_index_.clear();
    account_step_ = AccountStep::none;
    account_prompt_pending_ = false;
    flush_host_health(true);
}

bool Model::close_for_storage()
{
    const jobs::KnownStall known("Model::close_for_storage");
    recorder_.cancel();
    recorder_.join();
    if (recording_job_ != 0)
    {
        programme_jobs_.finish(recording_job_, recorder_.succeeded() ? 2 : 3, recorder_.result());
        recording_job_ = 0;
    }
    close();
    const bool programmes_closed = programme_jobs_.close();
    const bool library_closed = library_.close();
    return programmes_closed && library_closed;
}

void Model::poll()
{
    const diag::Section timed("frame: model poll");
    poll_programme_jobs();
    poll_source_check();
    check_sleep_timer();
    if (keyboard_ready_)
        iptv_ime_poll();
    poll_pin();
    continue_account_form();
    consume_refresh();
    poll_probe();
    flush_host_health(false);
    (void)reap_workers();
    start_refresh();
    if ((home_waiting_ || vod_.requested() || search_pending()) && !refreshing())
        stop_guide();
    poll_home_playback();
    poll_discovery();
    poll_refetch();
    poll_libraries();
    if (!home_waiting_ && !vod_.busy() && !vod_.requested() && !search_busy() && !search_pending())
        poll_guide();
    if (guide_load_due_)
    {
        load_guide();
        if (!guide_load_due_)
            rebuild_visible();
    }
    if ((counts_due_[0] || counts_due_[1]) && platform::monotonic_us() >= counts_retry_us_)
        for (const auto kind : {VodKind::movies, VodKind::series})
            if (counts_due_[static_cast<std::size_t>(kind)])
                count_saved(kind);
    const auto now = platform::unix_time();
    if (catalog_loaded_ && !home_waiting_ && !refreshing() && !vod_.busy() && !searching_ &&
        now >= next_schedule_check_)
    {
        // A failed scheduled refresh retries in an hour, not on every frame.
        next_schedule_check_ = now + 3600;
        if (refresh_needed())
            refresh();
    }
    jobs_.poll();
}

// ---- the workers ----
// The network is one turn for the app's own downloads, the workers let go included; a preview,
// a portal link and a recording have connections of their own. It is handed out here and in the
// start of each job, in this order: the channel list, an episode for Home, On Demand, search and
// the refetch (films, then shows), the guide, the address checks. A worker leaves it before it
// asks for a cache file's turn (CacheGate), so a long save keeps nobody off the network.
bool Model::network_free(const VodLibrary *except) const
{
    if (refreshing() || !jobs_.view().network_free())
        return false;
    for (const auto *job : {guide_job_.get(), guide_retired_.get()})
        if (job && !job->left_network.load())
            return false;
    for (const auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        if (library != except && library->on_network())
            return false;
    return true;
}
VodWait Model::waiting_for() const
{
    for (const auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        if (const auto wait = library->retired_wait(); wait != VodWait::download)
            return wait;
    if (guide_retired_)
        return guide_retired_->left_network.load() ? VodWait::saving : VodWait::stopping;
    return jobs_.view().stopping(jobs::JobClass::address_check) != 0 ? VodWait::stopping
                                                                     : VodWait::download;
}
bool Model::lists_idle(const VodLibrary *except) const
{
    for (const auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        if (library != except && (library->busy() || library->retiring()))
            return false;
    return true;
}
void Model::poll_libraries()
{
    const auto wait = waiting_for() != VodWait::download ? waiting_for()
                      : refreshing()                     ? VodWait::channels
                      : guide_job_                       ? VodWait::guide
                                                         : VodWait::download;
    const auto poll = [&](VodLibrary &library, bool turn)
    {
        library.set_wait(wait);
        const bool free = network_free(&library);
        library.poll(turn && free && lists_idle(&library), turn && free);
    };
    poll(vod_, !home_waiting_);
    const bool behind = home_waiting_ || vod_.requested();
    const bool refetch_movies = vod_refetching_ == static_cast<int>(VodKind::movies);
    const bool refetch_shows = vod_refetching_ == static_cast<int>(VodKind::series);
    poll(search_movies_, !behind && (searching_ || vod_overview_ || refetch_movies));
    poll(search_shows_,
         !behind && !search_movies_.requested() && (searching_ || vod_overview_ || refetch_shows));
    take_saved_lists();
    tell_libraries();
}
// Jobs begin in poll() alone, so this holds until the next one.
void Model::tell_libraries()
{
    VodLibrary *const libraries[] = {&vod_, &home_series_, &search_movies_, &search_shows_};
    for (auto *library : libraries)
        library->set_others_idle(
            std::none_of(std::begin(libraries), std::end(libraries), [&](const auto *other)
                         { return other != library && other->lists_coming() != 0; }));
}
unsigned Model::long_lists() const
{
    unsigned lists = 0;
    for (const auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        lists += library->lists_coming() + library->lists_held();
    return lists;
}
bool Model::reap_workers()
{
    bool clear = !disposer_.busy();
    for (auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        clear &= library->settle_retired();
    clear &= reap_guide();
    clear &= reap_probe();
    clear &= jobs_.stats().stopping == 0;
    return clear;
}
void Model::release_workers()
{
    cancel_home_play();
    home_series_.stop();
    stop_search_lists();
    vod_.stop();
    stop_guide();
    stop_probe();
}
// Ends the reads and saves of files whose name begins so; what was saved before stays.
void Model::interrupt_files(const std::string &prefix)
{
    for (auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        library->interrupt(prefix);
    for (auto *job : {guide_job_.get(), guide_retired_.get()})
        if (job && job->file.starts_with(prefix))
            job->interrupted.store(true);
}
void Model::wait_for_workers()
{
    interrupt_files();
    while (!reap_workers())
    {
        jobs_.resend_cancels(); // jobs_.poll() does it in a frame; nothing polls here
        platform::sleep_ms(5);
    }
    take_saved_lists();
}

// Playback needs the memory and the disk, so it ends a download and a save early. The list
// is fetched again afterwards by itself, twice at most in a row: for a viewer who goes on to
// the next video each time it then waits until it is opened, which finds it due.
void Model::requeue_interrupted(std::vector<VodKind> unfinished)
{
    std::vector<VodKind> ended;
    for (auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        for (const auto &list : library->take_interrupted())
        {
            const auto tries = ++interrupted_saves_[list.path];
            std::erase(unfinished, list.kind); // counted here
            if (tries <= kAutomaticTries && list.path == vod_.cache_file(list.kind))
                ended.push_back(list.kind);
        }
    for (const auto kind : unfinished)
        if (!saved_closing_[static_cast<std::size_t>(kind)] &&
            ++interrupted_saves_[vod_.cache_file(kind)] <= kAutomaticTries)
            ended.push_back(kind);
    for (const auto kind : ended)
        if (std::find(vod_refetch_.begin(), vod_refetch_.end(), kind) == vod_refetch_.end())
            vod_refetch_.push_back(kind);
}

// After a live refresh the saved on-demand lists are older than it: fetch them again.
void Model::refetch_on_demand()
{
    if (refresh_source_ != active_source_ || active_source_ != iptv::SourceKind::Xtream ||
        !vod_.available() || saved_unix_ == 0)
        return;
    vod_refetch_.clear();
    // Only lists opened before have a cache; the others wait until they are opened, but for
    // those playback cut short, which are still to be fetched by themselves.
    for (const auto kind : {VodKind::movies, VodKind::series})
    {
        const auto path = vod_.cache_file(kind);
        const auto cut = interrupted_saves_.find(path);
        std::FILE *file = std::fopen(path.c_str(), "rb");
        if (file)
            std::fclose(file);
        if (file || (cut != interrupted_saves_.end() && cut->second <= kAutomaticTries))
            vod_refetch_.push_back(kind);
    }
    if (vod_refetch_.empty())
        return;
    // Heap room for the download: a browse list not on screen is reread when next opened.
    const bool on_screen = view.tab == ViewState::on_demand_tab && view.vod_kind >= 0;
    if (on_screen)
        for (const auto kind : vod_refetch_)
            vod_.invalidate(kind);
    else
        vod_.release();
    diag::event("on-demand refetch queued: %zu lists", vod_refetch_.size());
}

// Runs the refetch queue in light mode, one list at a time, behind anything asked for.
void Model::poll_refetch()
{
    if (vod_refetching_ >= 0)
    {
        auto &library =
            vod_refetching_ == static_cast<int>(VodKind::movies) ? search_movies_ : search_shows_;
        if (searching_ || vod_overview_ || (!library.busy() && !library.requested()))
            vod_refetching_ = -1; // finished, stopped, or taken over by the overview or search
        else if (home_waiting_ || home_series_.requested() ||
                 (vod_.requested() &&
                  !(vod_.list_requested() && static_cast<int>(vod_.kind()) == vod_refetching_)))
        {
            library.stop();
            vod_refetch_.insert(vod_refetch_.begin(), static_cast<VodKind>(vod_refetching_));
            vod_refetching_ = -1;
            return;
        }
        else
            return;
    }
    if (vod_refetch_.empty() || searching_ || vod_overview_ || home_waiting_ || !network_free() ||
        !lists_idle() || checking_source() || vod_.requested() || home_series_.requested())
        return;
    const auto kind = vod_refetch_.front();
    vod_refetch_.erase(vod_refetch_.begin());
    auto &library = kind == VodKind::movies ? search_movies_ : search_shows_;
    // Not forced: a list already newer than the live one is left alone.
    library.configure_like(vod_, true);
    library.select_counts(kind);
    vod_refetching_ = static_cast<int>(kind);
}

// ---- the catalog ------------------------------------------------------------

void Model::load_cache()
{
    const diag::Section timed("frame: saved channel list read");
    const jobs::KnownStall known("load_cache");
    stop_guide();
    guide_ = {};
    guide_load_due_ = false;
    next_guide_check_ = 0;
    const std::uint64_t wanted = source_id(active_source_);
    iptv::Catalog cached;
    iptv::StoreReport report;
    const iptv::StoreStatus status = [&]
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "LoadCatalog");
        return iptv::LoadCatalog(cache_path(active_source_), &cached, {}, &report);
    }();
    catalog_loaded_ = status == iptv::StoreStatus::ok && report.catalog_version >= 5 &&
                      cached.source_id == wanted && !cached.empty() &&
                      active_source_ != iptv::SourceKind::BuiltIn;
    playlist_cache_needs_refresh_ =
        catalog_loaded_ && active_source_ == iptv::SourceKind::Custom && report.catalog_version < 6;
    catalog_ = catalog_loaded_ ? std::move(cached) : iptv::Catalog{};
    saved_unix_ = catalog_loaded_ ? report.saved_unix : 0;
    if (catalog_loaded_)
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "LoadPlaybackResults");
        (void)iptv::LoadPlaybackResults(path("prosperotv-playback-history.sqlite3"), wanted,
                                        &catalog_);
    }
    load_source_checks();
    const bool own = active_source_ != iptv::SourceKind::BuiltIn;
    health_[static_cast<unsigned>(active_source_)] = catalog_loaded_ ? SourceHealth::cached
                                                     : own           ? SourceHealth::saved
                                                                     : SourceHealth::empty;
    index_.build(catalog_);
    if (catalog_loaded_)
    {
        load_guide();
    }
    adopt_catalog(true);
}

// The catalog and its index are new: everything counted from them follows.
void Model::adopt_catalog(bool inspect)
{
    channel_names_ = library_.channel_names(source_id(active_source_));
    hidden_channels_ = library_.hidden_channels(source_id(active_source_));
    channel_order_ = library_.channel_order(source_id(active_source_), false);
    favorite_order_ = library_.channel_order(source_id(active_source_), true);
    if (!channel_names_.empty())
        index_.build(catalog_, channel_names_);
    vod_.set_catalog_saved(saved_unix_);
    vod_.playlist_updated();
    search_movies_.playlist_updated();
    search_shows_.playlist_updated();
    refresh_counts(inspect);
    {
        const jobs::KnownStall known("observe_channels");
        if (!catalog_.empty())
            (void)library_.observe_channels(selected_source_id_, catalog_, platform::unix_time());
        channel_history_ = library_.channel_history(selected_source_id_, catalog_);
    }
    hidden_categories_ = library_.hidden_categories(source_id(active_source_));
    category_rules_ = library_.category_rules(source_id(active_source_));
    folder_channels_ = library_.folder_channels(folder_);
    if (!provider_category_.empty() &&
        std::none_of(index_.provider_categories.begin(), index_.provider_categories.end(),
                     [this](const Facet &facet)
                     { return category_belongs(facet.value, provider_category_); }))
        provider_category_.clear();
    // A filter the new catalog has no word for cannot stay on.
    const auto kept = [](std::span<const Facet> facets, const std::string &selected)
    {
        if (selected.empty())
            return true;
        for (const Facet &facet : facets)
            if (equals_nocase(facet.value, selected))
                return true;
        return false;
    };
    if (!kept(countries(), country_))
        country_.clear();
    if (!kept(categories(), category_))
        category_.clear();
    if (!kept(languages(), language_))
        language_.clear();
    mark_lists();
    recount_groups();
    rebuild_visible();
}

// Which channels are favorites and which were watched: a few hundred ids at
// most, each found in the catalog at once, whatever its size.
void Model::mark_lists()
{
    marks_.assign(catalog_.size(), 0);
    const auto mark = [this](const std::vector<std::string> &ids, std::uint8_t bit)
    {
        for (const std::string &id : ids)
        {
            const std::size_t index = catalog_.Find(id);
            if (index != iptv::Catalog::npos)
                marks_[index] |= bit;
        }
    };
    mark(user_.favorite_ids, kFavoriteMark);
    mark(user_.recent_channel_ids, kRecentMark);
    mark_visibility();
}

void Model::recount_groups()
{
    group_sizes_.fill(0);
    const std::size_t count = std::min(index_.traits.size(), marks_.size());
    unsigned favorites = 0;
    unsigned recent = 0;
    unsigned news = 0;
    unsigned sports = 0;
    unsigned kids = 0;
    unsigned shown = 0;
    for (std::size_t index = 0; index < count; ++index)
    {
        const std::uint8_t trait = index_.traits[index];
        const std::uint8_t mark = marks_[index];
        if ((mark & 4u) != 0)
            continue;
        ++shown;
        if (index < channel_history_.size())
        {
            if (channel_history_[index].first_seen > 0)
                ++group_sizes_[static_cast<unsigned>(Group::recently_added)];
            if (channel_history_[index].watches > 0)
                ++group_sizes_[static_cast<unsigned>(Group::most_watched)];
        }
        favorites += (mark & kFavoriteMark) != 0 ? 1u : 0u;
        recent += (mark & kRecentMark) != 0 ? 1u : 0u;
        news += (trait & CatalogIndex::kNews) != 0 ? 1u : 0u;
        sports += (trait & CatalogIndex::kSports) != 0 ? 1u : 0u;
        kids += (trait & CatalogIndex::kKids) != 0 ? 1u : 0u;
    }
    group_sizes_[static_cast<unsigned>(Group::all)] = shown;
    group_sizes_[static_cast<unsigned>(Group::favorites)] = favorites;
    group_sizes_[static_cast<unsigned>(Group::recent)] = recent;
    group_sizes_[static_cast<unsigned>(Group::news)] = news;
    group_sizes_[static_cast<unsigned>(Group::sports)] = sports;
    group_sizes_[static_cast<unsigned>(Group::kids)] = kids;
}

// The channels the group, the filters and the search leave, in the order of
// the alphabet. A group and a picture size are bytes of the index, so a list
// of any length is narrowed by them at once; only a search or a filter by
// word reads the channels themselves.
void Model::rebuild_visible()
{
    if (index_.size() != catalog_.size())
        index_.build(catalog_, channel_names_);
    if (marks_.size() != catalog_.size())
        mark_lists();
    std::uint8_t trait_wanted = 0;
    std::uint8_t mark_wanted = 0;
    switch (group_)
    {
    case Group::favorites:
        mark_wanted = kFavoriteMark;
        break;
    case Group::recent:
        mark_wanted = kRecentMark;
        break;
    case Group::news:
        trait_wanted = CatalogIndex::kNews;
        break;
    case Group::sports:
        trait_wanted = CatalogIndex::kSports;
        break;
    case Group::kids:
        trait_wanted = CatalogIndex::kKids;
        break;
    default:
        break;
    }
    const bool by_word =
        !query_.empty() || !country_.empty() || !category_.empty() || !language_.empty();
    const auto guide_time = static_cast<std::int64_t>(platform::unix_time());

    visible_.clear();
    letter_starts_.fill(-1);
    for (const std::uint32_t index : index_.order)
    {
        if ((marks_[index] & 4u) != 0)
            continue;
        if (!provider_category_.empty())
        {
            const auto channel = catalog_[index];
            bool matches = category_belongs(channel.group_title, provider_category_);
            for (const auto category : channel.alternate_group_titles)
                matches = matches || category_belongs(category, provider_category_);
            if (!matches)
                continue;
        }
        if (group_ == Group::favorites && !folder_.empty() &&
            !folder_channels_.contains(std::string(catalog_[index].id)))
            continue;
        const std::uint8_t trait = index_.traits[index];
        if ((trait & trait_wanted) != trait_wanted || (marks_[index] & mark_wanted) != mark_wanted)
            continue;
        const unsigned quality = trait & CatalogIndex::kQualityMask;
        if (quality_ != kQualityAny && quality != quality_)
            continue;
        if (by_word)
        {
            const iptv::ChannelView channel = this->channel(index);
            if (!matches_channel_filters(channel, country_, category_, language_) ||
                (!matches_query(channel, query_, quality) &&
                 !guide_.matches_now(channel.id, query_, guide_time)))
                continue;
        }
        int &start = letter_starts_[index_.letters[index]];
        if (start < 0)
            start = static_cast<int>(visible_.size());
        visible_.push_back(index);
    }
    const auto &saved_order = group_ == Group::favorites ? favorite_order_ : channel_order_;
    const bool ranked = group_ == Group::recently_added || group_ == Group::most_watched;
    if (ranked)
    {
        const auto rank = [this](unsigned index)
        {
            if (index >= channel_history_.size())
                return std::int64_t{0};
            return group_ == Group::recently_added ? channel_history_[index].first_seen
                                                   : channel_history_[index].watches;
        };
        std::erase_if(visible_, [&](unsigned index) { return rank(index) == 0; });
        std::stable_sort(visible_.begin(), visible_.end(),
                         [&](unsigned a, unsigned b) { return rank(a) > rank(b); });
    }
    else if (!saved_order.empty())
    {
        std::vector<std::size_t> ranks(catalog_.size(), saved_order.size());
        for (std::size_t i = 0; i < saved_order.size(); ++i)
            if (const auto at = catalog_.Find(saved_order[i]); at != iptv::Catalog::npos)
                ranks[at] = i;
        std::stable_sort(visible_.begin(), visible_.end(),
                         [&](unsigned a, unsigned b) { return ranks[a] < ranks[b]; });
    }
    if (ranked || !saved_order.empty())
    {
        letter_starts_.fill(-1);
        for (std::size_t i = 0; i < visible_.size(); ++i)
        {
            int &start = letter_starts_[index_.letters[visible_[i]]];
            if (start < 0)
                start = static_cast<int>(i);
        }
    }
    visible_count_ = static_cast<unsigned>(visible_.size());
    ++revision_;
}

int Model::letter_at(unsigned position) const
{
    return position < visible_count_ ? index_.letters[visible_[position]] : 0;
}

std::string Model::number_label(unsigned catalog_index) const
{
    if (catalog_index >= channel_count())
        return {};
    const auto value = channel(catalog_index).channel_number;
    return iptv::ValidChannelNumber(value) ? std::string(value)
                                           : std::to_string(number_of(catalog_index));
}

int Model::position_for_number(std::string_view number) const
{
    if (!iptv::ValidChannelNumber(number))
        return -1;
    int found = -1;
    for (unsigned position = 0; position < visible_count(); ++position)
        if (number_label(visible(position)) == number)
        {
            if (found >= 0)
                return -2;
            found = static_cast<int>(position);
        }
    return found;
}

int Model::position_of(std::string_view channel_id) const
{
    const std::size_t index = catalog_.Find(channel_id);
    if (index == iptv::Catalog::npos || index >= index_.ranks.size())
        return -1;
    if (group_ == Group::recently_added || group_ == Group::most_watched ||
        !(group_ == Group::favorites ? favorite_order_ : channel_order_).empty())
    {
        const auto found = std::find(visible_.begin(), visible_.end(), index);
        return found == visible_.end() ? -1 : static_cast<int>(found - visible_.begin());
    }
    // The list is in the order of the alphabet, and so are the ranks: the
    // channel is where its rank falls.
    const std::uint32_t rank = index_.ranks[index];
    const auto first = visible_.begin();
    const auto last = first + visible_count_;
    const auto found =
        std::lower_bound(first, last, rank, [this](std::uint32_t entry, std::uint32_t wanted)
                         { return index_.ranks[entry] < wanted; });
    return found != last && *found == index ? static_cast<int>(found - first) : -1;
}

std::optional<iptv::ChannelView> Model::find(std::string_view channel_id) const
{
    const std::size_t index = catalog_.Find(channel_id);
    if (index == iptv::Catalog::npos)
    {
        const auto media = vod_.catalog().Find(channel_id);
        return media == iptv::Catalog::npos
                   ? std::nullopt
                   : std::optional<iptv::ChannelView>(vod_.catalog()[media]);
    }
    return channel(static_cast<unsigned>(index));
}

// ---- groups, search and filters ----------------------------------------------

void Model::set_group(Group group)
{
    if (group == group_ || group >= Group::count)
        return;
    group_ = group;
    rebuild_visible();
    diag::event("list %d chosen: %u of %u channels shown", static_cast<int>(group), visible_count(),
                channel_count());
}

void Model::set_query(std::string_view query)
{
    const std::string next(query.substr(0, IPTV_IME_MAX_TEXT_BYTES - 1u));
    if (next == query_)
        return;
    query_ = next;
    rebuild_visible();
    diag::event("search \"%s\": %u of %u channels shown", query_.c_str(), visible_count(),
                channel_count());
}

void Model::set_country(std::string_view value)
{
    if (country_ == value)
        return;
    country_ = value;
    rebuild_visible();
}

void Model::set_category(std::string_view value)
{
    if (category_ == value)
        return;
    category_ = value;
    rebuild_visible();
}

void Model::set_language(std::string_view value)
{
    if (language_ == value)
        return;
    language_ = value;
    rebuild_visible();
}

void Model::set_quality(unsigned quality)
{
    if (quality >= kQualityCount || quality == quality_)
        return;
    quality_ = quality;
    rebuild_visible();
}

bool Model::filtering() const
{
    return !provider_category_.empty() || !query_.empty() || !country_.empty() ||
           !category_.empty() || !language_.empty() || quality_ != kQualityAny;
}

void Model::clear_filters()
{
    if (!filtering())
        return;
    iptv_ime_cancel();
    query_.clear();
    provider_category_.clear();
    country_.clear();
    category_.clear();
    language_.clear();
    quality_ = kQualityAny;
    rebuild_visible();
}

bool Model::ask_query()
{
    if (!keyboard_ready_)
    {
        notify(Level::warning, tr("The keyboard is not available"),
               tr("Close ProsperoTV and open it again."));
        return false;
    }
    iptv_ime_request_prompt(query_.c_str(), tr("Search channels or programmes on now"),
                            tr("Channel or programme title"), IPTV_IME_BUFFER_CHARACTERS,
                            &Model::on_query, this);
    return true;
}

void Model::on_query(const char *text, void *self)
{
    if (self != nullptr && text != nullptr)
        static_cast<Model *>(self)->set_query(text);
}

// ---- one channel ----------------------------------------------------------------

bool Model::is_favorite(const iptv::ChannelView &channel) const
{
    const auto index = catalog_.Find(channel.id);
    if (index < marks_.size())
        return (marks_[index] & kFavoriteMark) != 0;
    return iptv::IsFavorite(user_, channel.id);
}

bool Model::is_recent(const iptv::ChannelView &channel) const
{
    const auto index = catalog_.Find(channel.id);
    if (index < marks_.size())
        return (marks_[index] & kRecentMark) != 0;
    return iptv::IsRecentChannel(user_, channel.id);
}

Model::Starred Model::toggle_favorite(unsigned catalog_index)
{
    if (catalog_index >= channel_count())
        return Starred::failed;
    const std::vector<std::string> previous = user_.favorite_ids;
    const bool favorite = iptv::ToggleFavorite(&user_, catalog_[catalog_index].id);
    if (user_.favorite_ids == previous)
        return Starred::failed;
    if (iptv::SaveUserState(path("iptv-favorites-v1.bin"), path("iptv-history-v1.bin"), user_) !=
        iptv::UserStateStatus::ok)
    {
        user_.favorite_ids = previous;
        return Starred::failed;
    }
    mark_lists();
    recount_groups();
    // Only the favorites list changes shape; everywhere else the channel
    // stays where it is and only wears a star.
    if (group_ == Group::favorites)
        rebuild_visible();
    diag::event("favorite %s: \"%s\"", favorite ? "added" : "removed",
                std::string(catalog_[catalog_index].name).c_str());
    return favorite ? Starred::added : Starred::removed;
}

// ---- playback -----------------------------------------------------------------------

std::optional<PlayRequest> Model::preview_request(std::string_view channel_id) const
{
    return playback_allowed() ? probe_request(channel_id) : std::nullopt;
}
std::optional<PlayRequest> Model::probe_request(std::string_view channel_id) const
{
    if (sleep_timer.sleeping())
        return {};
    const auto index = catalog_.Find(channel_id);
    if (index >= catalog_.size() || pin_prompt() ||
        hidden_channels_.contains(std::string(channel_id)) ||
        catalog_[index].media_kind != iptv::MediaKind::live || !content_allowed(catalog_[index]))
        return {};
    const auto channel = this->channel(static_cast<unsigned>(index));
    PlayRequest request;
    request.channel_id = channel.id;
    request.channel_name = channel.name;
    request.source_id = channel.source_id;
    if (!channel.url.empty())
        request.urls.emplace_back(channel.url);
    for (const auto url : channel.alternate_urls)
        if (!url.empty())
            request.urls.emplace_back(url);
    request.user_agent = channel.http_user_agent;
    request.referrer = channel.http_referrer;
    apply_source_http(request);
    if (active_source_ == iptv::SourceKind::Tvheadend)
    {
        request.authorization = local_tv_authorization(local_source_);
        request.credential_origin = local_source_.url;
    }
    request.record_channel_result = false;
    if (active_source_ == iptv::SourceKind::Portal)
    {
        request.portal = portal_;
        request.portal_command = channel.portal_command;
    }
    apply_routes(request);
    return request.urls.empty() && request.portal_command.empty() ? std::nullopt
                                                                  : std::optional{request};
}

bool Model::play_channel(std::string_view channel_id)
{
    const auto index = catalog_.Find(channel_id);
    return index < catalog_.size() && play(static_cast<unsigned>(index));
}

std::optional<unsigned> Model::previous_channel(std::string_view current) const
{
    for (const auto &id : user_.recent_channel_ids)
    {
        if (id == current)
            continue;
        const auto index = catalog_.Find(id);
        if (index != iptv::Catalog::npos && (marks_[index] & 4u) == 0 &&
            content_allowed(catalog_[index]))
            return static_cast<unsigned>(index);
    }
    return std::nullopt;
}

bool Model::play(unsigned catalog_index)
{
    if (!playback_allowed())
        return false;
    if (catalog_index >= channel_count() || pin_prompt() ||
        hidden_channels_.contains(std::string(catalog_[catalog_index].id)) ||
        catalog_[catalog_index].media_kind != iptv::MediaKind::live ||
        !content_allowed(catalog_[catalog_index]))
        return false;
    clear_home_playback();
    const iptv::ChannelView channel = this->channel(catalog_index);
    sleep_timer.wake();
    play_request_ = {};
    play_request_.channel_id = channel.id;
    play_request_.channel_name = channel.name;
    if (!channel.url.empty())
        play_request_.urls.emplace_back(channel.url);
    for (const std::string_view alternate : channel.alternate_urls)
        if (!alternate.empty())
            play_request_.urls.emplace_back(alternate);
    play_request_.user_agent = channel.http_user_agent;
    play_request_.referrer = channel.http_referrer;
    apply_source_http(play_request_);
    if (active_source_ == iptv::SourceKind::Tvheadend)
    {
        play_request_.authorization = local_tv_authorization(local_source_);
        play_request_.credential_origin = local_source_.url;
    }
    play_request_.source_id = channel.source_id;
    if (active_source_ == iptv::SourceKind::Portal)
    {
        play_request_.portal = portal_;
        play_request_.portal_command = channel.portal_command;
        if (channel.portal_command.empty())
            return false;
    }
    play_request_.live = true;
    play_request_.reconnect_live = active_source_ == iptv::SourceKind::Xtream ||
                                   active_source_ == iptv::SourceKind::HDHomeRun ||
                                   active_source_ == iptv::SourceKind::Tvheadend;
    play_requested_ = !play_request_.urls.empty();
    diag::event("play asked: \"%s\" id=%s addresses=%zu source=%d own user agent=%s referrer=%s",
                play_request_.channel_name.c_str(), play_request_.channel_id.c_str(),
                play_request_.urls.size(), static_cast<int>(active_source_),
                play_request_.user_agent.empty() ? "no" : "yes",
                play_request_.referrer.empty() ? "no" : "yes");
    for (const std::string &address : play_request_.urls)
        diag::event("  address: %s", redact_address(address).c_str());
    if (!play_requested_)
        return false;
    const std::vector<std::string> previous = user_.recent_channel_ids;
    (void)iptv::AddRecentChannel(&user_, channel.id);
    if (iptv::SaveUserState(path("iptv-favorites-v1.bin"), path("iptv-history-v1.bin"), user_) !=
        iptv::UserStateStatus::ok)
        user_.recent_channel_ids = previous;
    if (library_.ready() && !library_.remember_channel(selected_source_id_, channel.id))
        notify(Level::warning, tr("The last channel could not be saved"));
    mark_lists();
    return true;
}

bool Model::take_play_request(PlayRequest *request)
{
    if (!playback_allowed())
    {
        play_requested_ = false;
        play_request_ = {};
        return false;
    }
    if (request == nullptr || !play_requested_)
        return false;
    *request = std::move(play_request_);
    play_request_ = {};
    play_requested_ = false;
    apply_routes(*request);
    return true;
}

void Model::report_watch(std::string_view channel_id)
{
    const auto index = catalog_.Find(channel_id);
    if (index == iptv::Catalog::npos || catalog_[index].media_kind != iptv::MediaKind::live)
        return;
    if (library_.record_watch(selected_source_id_, channel_id))
    {
        {
            const jobs::KnownStall known("channel_history");
            channel_history_ = library_.channel_history(selected_source_id_, catalog_);
        }
        recount_groups();
        rebuild_visible();
    }
}

void Model::report_playback_failure(const char *channel_id, const char *channel_name, int result,
                                    unsigned attempts, const char *detail)
{
    diag::event("playback failed: \"%s\" id=%s result=%d",
                channel_name != nullptr ? channel_name : "",
                channel_id != nullptr ? channel_id : "", result);
    if (result >= 0)
        return;
    failure_ = {};
    failure_.channel_id = channel_id != nullptr ? channel_id : "";
    failure_.channel_name =
        channel_name != nullptr && *channel_name != '\0' ? channel_name : tr("this channel");
    failure_.reason =
        detail != nullptr && *detail != '\0' ? detail : tr("The channel may be offline right now.");
    failure_.attempts = attempts;
    failure_.can_retry = catalog_.Find(failure_.channel_id) != iptv::Catalog::npos;
    has_failure_ = true;
    std::fprintf(stderr, "[ProsperoTV][player] channel=%s result=%d attempts=%u reason=%s\n",
                 failure_.channel_id.c_str(), result, attempts, failure_.reason.c_str());
}

void Model::dismiss_failure()
{
    has_failure_ = false;
    failure_ = {};
}

bool Model::retry_failure()
{
    if (!has_failure_)
        return false;
    const std::string channel_id = failure_.channel_id;
    dismiss_failure();
    const std::size_t index = catalog_.Find(channel_id);
    return index != iptv::Catalog::npos && play(static_cast<unsigned>(index));
}

// ---- sources -------------------------------------------------------------------------

void Model::use_source(iptv::SourceKind source)
{
    if (library_.ready())
    {
        if (source == iptv::SourceKind::HDHomeRun || source == iptv::SourceKind::Tvheadend)
        {
            const auto found =
                std::find_if(sources_.begin(), sources_.end(), [source](const SavedSource &s)
                             { return s.kind == static_cast<int>(source); });
            if (found != sources_.end())
                use_saved_source(found->id);
            else
                add_source(source);
            return;
        }
        use_saved_source(static_cast<int>(source) + 1);
        return;
    }
    diag::event("source chosen: %d (set up=%d, an update running=%d)", static_cast<int>(source),
                is_set_up(source) ? 1 : 0, refresh_thread_ != nullptr ? 1 : 0);
    if (refresh_thread_ != nullptr)
    {
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then choose the source again."));
        return;
    }
    if (!is_set_up(source))
    {
        edit_source(source);
        return;
    }
    const bool changed = source != active_source_;
    if (changed)
    {
        active_source_ = source;
        load_cache();
    }
    if (iptv::SaveActiveSource(path("iptv-active-source-v1.txt"), source) !=
        iptv::SourceStateStatus::ok)
        notify(Level::warning, tr("The choice could not be saved"),
               tr("It holds until ProsperoTV is closed."));
    else if (changed)
        notify(Level::ready, std::string(tr("Now using ")) + source_name(source));
    set_source_text(std::string(tr("Using ")) + source_name(source),
                    catalog_loaded_ ? tr("Showing the saved copy while a new one downloads.")
                                    : tr("Nothing is saved yet. Downloading it now."));
    refresh();
}

void Model::edit_source(iptv::SourceKind source)
{
    if (!require_parent() || iptv_ime_busy())
        return;
    if (source == iptv::SourceKind::BuiltIn)
        return;
    if (refresh_thread_ != nullptr)
    {
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then edit the source."));
        return;
    }
    if (!keyboard_ready_)
    {
        notify(Level::warning, tr("The keyboard is not available"),
               tr("Close ProsperoTV and open it again."));
        return;
    }
    editing_source_id_ = static_cast<int>(source) + 1;
    if (source == iptv::SourceKind::HDHomeRun || source == iptv::SourceKind::Tvheadend)
    {
        local_form_ = local_source_;
        local_form_.kind = static_cast<int>(source);
        account_step_ = AccountStep::local_address;
        account_prompt_pending_ = true;
        return;
    }
    if (source == iptv::SourceKind::Portal)
    {
        portal_form_ = portal_;
        account_step_ = AccountStep::portal_address;
        account_prompt_pending_ = true;
        return;
    }
    if (source == iptv::SourceKind::Custom)
    {
        iptv_ime_request_prompt(custom_url_.c_str(), tr("Playlist address"),
                                "http(s)://host/playlist.m3u", IPTV_IME_BUFFER_CHARACTERS,
                                &Model::on_custom_url, this);
        return;
    }
    account_form_ = xtream_;
    account_step_ = AccountStep::server;
    account_prompt_pending_ = true;
}

void Model::on_custom_url(const char *text, void *self)
{
    if (self != nullptr && text != nullptr)
        static_cast<Model *>(self)->apply_custom_url(text);
}

void Model::apply_custom_url(const char *url)
{
    if (refresh_thread_ != nullptr)
    {
        notify(Level::warning, tr("The address was not changed"),
               tr("An update was still running."));
        return;
    }
    if (!usb_playlist_path(url) && !iptv::http::IsSupportedPlaylistUrl(url))
    {
        notify(Level::error, tr("That address cannot be used"),
               tr("It must start with http:// or https:// and have no spaces."));
        return;
    }
    if (save_source_form(url, nullptr) && editing_source_id_ == 2)
        (void)iptv::SaveCustomSourceUrl(path("iptv-custom-source-v1.txt"), url);
}

void Model::continue_account_form()
{
    // The keyboard reports no cancel: a form whose prompt closed unanswered ends here.
    if (!account_prompt_pending_ && account_step_ != AccountStep::none && !iptv_ime_busy())
    {
        account_step_ = AccountStep::none;
        account_form_ = {};
        portal_form_ = {};
        local_form_ = {};
        http_form_ = {};
        return;
    }
    // Another prompt (a PIN, a search) is open: ask once it closes.
    if (!account_prompt_pending_ || !keyboard_ready_ || iptv_ime_busy())
        return;
    switch (account_step_)
    {
    case AccountStep::server:
        iptv_ime_request_prompt(account_form_.server_url.c_str(), tr("Xtream server (1 of 3)"),
                                "http(s)://provider.example:port", IPTV_IME_BUFFER_CHARACTERS,
                                &Model::on_account_server, this);
        break;
    case AccountStep::username:
        iptv_ime_request_prompt(account_form_.username.c_str(), tr("Xtream user name (2 of 3)"),
                                tr("User name"), IPTV_IME_BUFFER_CHARACTERS,
                                &Model::on_account_username, this);
        break;
    case AccountStep::password:
        iptv_ime_request_password(tr("Xtream password (3 of 3)"), tr("Password"),
                                  IPTV_IME_BUFFER_CHARACTERS, &Model::on_account_password, this);
        break;
    case AccountStep::portal_address:
        iptv_ime_request_prompt(portal_form_.url.c_str(), tr("Portal address (1 of 2)"),
                                "http(s)://provider.example/stalker_portal/c/",
                                IPTV_IME_BUFFER_CHARACTERS, &Model::on_portal_address, this);
        break;
    case AccountStep::portal_mac:
        iptv_ime_request_prompt(portal_form_.mac.c_str(), tr("Portal MAC code (2 of 2)"),
                                "00:1A:79:12:34:56", 17, &Model::on_portal_mac, this);
        break;
    case AccountStep::local_address:
        iptv_ime_request_prompt(
            local_form_.url.c_str(),
            local_form_.kind == 4 ? tr("HDHomeRun address") : tr("Tvheadend address"),
            local_form_.kind == 4 ? "http://192.168.1.10" : "http://192.168.1.10:9981",
            IPTV_IME_BUFFER_CHARACTERS, &Model::on_local_address, this);
        break;
    case AccountStep::local_username:
        iptv_ime_request_prompt(local_form_.username.c_str(), tr("Tvheadend user name"),
                                tr("Leave empty when this server needs no account"),
                                IPTV_IME_BUFFER_CHARACTERS, &Model::on_local_username, this);
        break;
    case AccountStep::local_password:
        iptv_ime_request_password(tr("Tvheadend password"), tr("Password"),
                                  IPTV_IME_BUFFER_CHARACTERS, &Model::on_local_password, this);
        break;
    case AccountStep::http_user_agent:
        iptv_ime_request_prompt(http_form_.user_agent.c_str(), tr("Source user agent (1 of 3)"),
                                tr("Leave empty for the default"), IPTV_IME_BUFFER_CHARACTERS,
                                &Model::on_http_user_agent, this);
        break;
    case AccountStep::http_extra:
        iptv_ime_request_prompt("", tr("Custom HTTP header"),
                                tr("Name: value; empty to save; - to clear all"),
                                IPTV_IME_BUFFER_CHARACTERS, &Model::on_http_extra, this);
        break;
    case AccountStep::http_referrer:
        iptv_ime_request_prompt(http_form_.referrer.c_str(), tr("Source referrer (2 of 3)"),
                                "https://provider.example/", IPTV_IME_BUFFER_CHARACTERS,
                                &Model::on_http_referrer, this);
        break;
    case AccountStep::none:
        break;
    }
    // A dropped request stays pending and is asked again next frame.
    if (iptv_ime_busy() || account_step_ == AccountStep::none)
        account_prompt_pending_ = false;
}

void Model::on_account_server(const char *text, void *self)
{
    if (self != nullptr && text != nullptr)
        static_cast<Model *>(self)->apply_account_server(text);
}

void Model::on_account_username(const char *text, void *self)
{
    if (self != nullptr && text != nullptr)
        static_cast<Model *>(self)->apply_account_username(text);
}

void Model::on_account_password(const char *text, void *self)
{
    if (self != nullptr && text != nullptr)
        static_cast<Model *>(self)->apply_account_password(text);
}

void Model::apply_account_server(const char *server)
{
    std::string normalized;
    if (server == nullptr || !iptv::NormalizeXtreamServerUrl(server, &normalized))
    {
        account_step_ = AccountStep::none;
        notify(Level::error, tr("That server address cannot be used"),
               tr("It must start with http:// or https://."));
        return;
    }
    account_form_.server_url = std::move(normalized);
    account_step_ = AccountStep::username;
    account_prompt_pending_ = true;
}

void Model::apply_account_username(const char *username)
{
    if (!valid_credential(username))
    {
        account_step_ = AccountStep::none;
        notify(Level::error, tr("The user name cannot be empty"));
        return;
    }
    account_form_.username = username;
    account_step_ = AccountStep::password;
    account_prompt_pending_ = true;
}

void Model::apply_account_password(const char *password)
{
    account_step_ = AccountStep::none;
    if (!valid_credential(password))
    {
        notify(Level::error, tr("The password cannot be empty"));
        return;
    }
    account_form_.password = password;
    if (!iptv::ValidateXtreamCredentials(account_form_))
    {
        notify(Level::error, tr("The account was not accepted"),
               tr("Check the server address, the user name and the password."));
        return;
    }
    if (save_source_form(account_form_.server_url, &account_form_) && editing_source_id_ == 3)
        (void)iptv::SaveXtreamCredentials(path("prosperotv-xtream-v1.txt"), account_form_);
    account_form_ = {};
}

// ---- the download ---------------------------------------------------------------------

void Model::refresh()
{
    stop_probe();
    cancel_source_check("Check stopped for source refresh");
    cancel_home_play();
    stop_search_lists();
    vod_.stop();
    stop_guide();
    next_schedule_check_ = platform::unix_time() + 3600;
    diag::event("channel list update asked: source=%d set up=%d already running=%d",
                static_cast<int>(active_source_), is_set_up(active_source_) ? 1 : 0,
                refresh_thread_ != nullptr ? 1 : 0);
    if (refresh_thread_ != nullptr)
    {
        refresh_queued_ = true;
        return;
    }
    refresh_queued_ = false;
    if (!is_set_up(active_source_))
    {
        if (active_source_ == iptv::SourceKind::Xtream ||
            active_source_ == iptv::SourceKind::Portal)
            edit_source(active_source_);
        return;
    }

    refresh_before_ = health_[static_cast<unsigned>(active_source_)];
    health_[static_cast<unsigned>(active_source_)] = SourceHealth::refreshing;
    refresh_count_.store(0, std::memory_order_relaxed);
    set_status(tr("Updating"), Level::busy);
    say_downloading();
    catalog_failed_ = false;
    catalog_error_.clear();
    refresh_wait_told_ = false;
    refresh_queued_ = true;
    start_refresh();
}
void Model::say_downloading()
{
    set_source_text(std::string(tr("Downloading ")) + source_name(active_source_),
                    catalog_loaded_ ? tr("The saved channels stay available meanwhile.")
                                    : tr("This can take a minute the first time."));
}
// For a source left or removed before its update began.
void Model::drop_queued_refresh()
{
    if (!refresh_queued_ || refresh_running())
        return;
    refresh_queued_ = false;
    health_[static_cast<unsigned>(active_source_)] =
        refresh_before_ == SourceHealth::refreshing ? SourceHealth::saved : refresh_before_;
    ++revision_;
}
// The queued download, once every worker let go has left the network and its memory.
void Model::start_refresh()
{
    if (!refresh_queued_ || refresh_thread_ != nullptr)
        return;
    if (!reap_workers())
    {
        if (const auto wait = waiting_for(); !refresh_wait_told_ && wait != VodWait::download)
        {
            refresh_wait_told_ = true;
            set_source_text(tr("The update has not started yet"),
                            wait == VodWait::saving
                                ? tr("Waiting for the list to be saved")
                                : tr("Waiting for the previous download to stop"));
        }
        return;
    }
    refresh_queued_ = false;
    if (refresh_wait_told_)
        say_downloading();
    refresh_wait_told_ = false;
    const bool custom = active_source_ == iptv::SourceKind::Custom;
    const bool account = active_source_ == iptv::SourceKind::Xtream;
    refresh_source_ = active_source_;
    refresh_saved_source_id_ = selected_source_id_;
    refresh_http_ =
        saved_source(selected_source_id_) ? *saved_source(selected_source_id_) : SavedSource{};
    refresh_url_ = custom ? custom_url_ : std::string();
    refresh_cache_path_ = cache_path(active_source_);
    refresh_source_id_ = source_id(active_source_);
    refresh_account_ = account ? xtream_ : iptv::XtreamCredentials{};
    refresh_portal_ = active_source_ == iptv::SourceKind::Portal ? portal_ : PortalCredentials{};
    refresh_local_ = local_source_;

    refresh_done_.store(false, std::memory_order_relaxed);
    stop_requested_.store(false, std::memory_order_relaxed);
    refresh_count_.store(0, std::memory_order_relaxed);
    pending_saved_ = false;
    pending_account_ = iptv::XtreamStatus::ok;
    pending_account_info_ = {};
    pending_account_message_.clear();

    refresh_thread_ = platform::thread_start(&Model::refresh_entry, this, kCatalogThreadStackBytes,
                                             "iptv-catalog");
    if (refresh_thread_ != nullptr)
        return;

    health_[static_cast<unsigned>(active_source_)] =
        refresh_before_ == SourceHealth::refreshing ? SourceHealth::error : refresh_before_;
    set_status(tr("Update failed"), Level::error);
    set_source_text(tr("The update could not start"), tr("Press Options to try again."));
    if (!catalog_loaded_)
    {
        health_[static_cast<unsigned>(active_source_)] = SourceHealth::error;
        catalog_failed_ = true;
        catalog_error_ = tr("The update could not start. Try again.");
    }
    else
    {
        notify(Level::warning, tr("The update could not start"), tr("Press Options to try again."));
    }
}

// ---- server address probes ----

// Writes changed address health at most once a second; nothing in steady state.
void Model::flush_host_health(bool now)
{
    const auto clock = platform::monotonic_us();
    if (!now && clock < next_health_flush_us_ && next_health_flush_us_ - clock <= 1000000u)
        return;
    next_health_flush_us_ = clock + 1000000u;
    if (!library_.ready() || !routes_.has_dirty())
        return;
    const jobs::DiskScope disk(jobs::Disk::small, "flush_host_health");
    for (const auto &[row, host] : routes_.take_dirty())
        (void)library_.save_host_health(row, host);
}

// One sign-in at a time, only while nothing else downloads; anything asked for stops it
// (Model::admit, Model::cancel_running).
bool Model::probe_wanted() const
{
    return probe_held(refresh_queued_ || home_waiting_ || vod_.requested() ||
                          home_series_.requested() || search_pending() || !vod_refetch_.empty() ||
                          checking_source(),
                      recording(), check_blocked_);
}
bool Model::probe_busy() const
{
    return probe_ && probe_->running() && !probe_->let_go();
}
void Model::poll_probe()
{
    if (probe_ && probe_->ended())
        finish_probe(*std::exchange(probe_, {}));
    else if (probe_ && probe_->let_go())
        probe_retired_.push_back(std::exchange(probe_, {}));
    (void)reap_probe();
    // Not while it would be refused: block_source_check() would cancel it in the same frame.
    if (!probe_ && !probe_wanted() && library_.ready() &&
        routes_.has_due_probe(platform::unix_time()))
    {
        probe_ = std::make_shared<ProbeJob>(this);
        jobs_.submit(probe_);
    }
}
// As it is admitted: the address to check, or none, and the job drops.
bool Model::prepare_probe(ProbeJob &job)
{
    const auto probe = routes_.next_probe(platform::unix_time());
    if (!probe)
        return false;
    job.probe = *probe;
    job.taken = true;
    const auto *source = saved_source(probe->row);
    std::string url;
    if (!source || source->kind != 2 ||
        !iptv::BuildXtreamApiUrl({source->url, source->username, source->password}, "", &url) ||
        !iptv::RebaseUrl(url, source->url, probe->url, &job.url))
    {
        job.result = HostRoutes::ProbeResult::refused;
        job.error = "Sign-in refused";
        return false;
    }
    for (const auto &other : routes_.order(probe->row))
        if (std::string moved;
            other != probe->url && iptv::RebaseUrl(url, source->url, other, &moved))
            job.others.emplace_back(std::move(moved), other);
    job.http = *source;
    job.http.url = probe->url;
    return true;
}

// Lets it go without waiting; reported once it ends. Whoever connects next asks releasing().
void Model::stop_probe()
{
    if (!probe_)
        return;
    jobs_.cancel(probe_);
    if (probe_->ended())
        finish_probe(*probe_);
    else
        probe_retired_.push_back(probe_);
    probe_.reset();
}
bool Model::reap_probe()
{
    std::erase_if(probe_retired_,
                  [&](const auto &job)
                  {
                      if (!job->ended())
                          return false;
                      finish_probe(*job);
                      return true;
                  });
    return probe_retired_.empty();
}
void Model::finish_probe(ProbeJob &job)
{
    if (job.taken)
        routes_.probe_finished(job.probe, job.result, platform::unix_time(), std::move(job.error));
    job.taken = false;
}

void Model::ProbeJob::run()
{
    using Result = HostRoutes::ProbeResult;
    if (!cancelled() && platform::network_init() == iptv::http::Status::ok)
    {
        const Resource network(*this);
        const auto &control = request();
        iptv::http::RequestHeaders headers{http.user_agent.c_str(), http.referrer.c_str()};
        headers.extra_headers = http.extra_headers.c_str();
        headers.credential_origin = http.url.c_str();
        constexpr std::size_t limit = 64u * 1024u;
        auto buffer = std::make_unique<char[]>(limit + 1);
        const auto reply =
            platform::fetch(url.c_str(), buffer.get(), limit + 1, limit, &control, &headers);
        const std::string_view body(buffer.get(), std::min(reply.bytes, limit));
        const bool shape = signin_shape(body);
        switch (classify(reply, Endpoint::signin, false, shape))
        {
        case Verdict::next:
        case Verdict::broke:
            result = Result::failed;
            error = failure_text(reply, shape);
            // Unreachable the way every other address is too: the console is offline.
            if (offline_failure(reply))
            {
                result = Result::offline;
                for (const auto &[other, origin] : others)
                {
                    headers.credential_origin = origin.c_str();
                    const auto answer = platform::fetch(other.c_str(), buffer.get(), limit + 1,
                                                        limit, &control, &headers);
                    if (!offline_failure(answer))
                    {
                        result = Result::failed;
                        break;
                    }
                }
            }
            break;
        case Verdict::answered:
            if (reply.status == iptv::http::Status::http_status_error)
            {
                result = Result::refused;
                error = failure_text(reply);
            }
            else
            {
                iptv::XtreamAuth auth;
                const auto status = iptv::ParseXtreamAuth(body, &auth);
                result = status == iptv::XtreamStatus::authentication_failed ? Result::refused
                                                                             : Result::ok;
            }
            break;
        default:
            break;
        }
        if (cancelled())
            result = Result::cancelled;
        platform::network_shutdown();
    }
}

void *Model::refresh_entry(void *self)
{
    static_cast<Model *>(self)->run_refresh();
    return nullptr;
}

// Runs on the worker thread. It touches only the pending_ and refresh_
// members, which the frame loop leaves alone until refresh_done_ is set.
//
// The list is read as it arrives: each piece of the download goes to a parser
// that puts its channels into pending_catalog_ and keeps nothing else, so a
// list of a hundred megabytes costs the memory of its channels and no more.
// The index of the new catalog is built here too, before the frame loop is
// told: taking the catalog over is then a matter of a few moves.
void Model::run_refresh()
{
    pending_fetch_ = {};
    pending_catalog_ = {};
    pending_index_.clear();
    pending_report_ = {};
    pending_saved_ = false;
    pending_account_ = iptv::XtreamStatus::ok;
    pending_account_info_ = {};
    pending_account_stage_.clear();
    pending_account_message_.clear();
    pending_server_hint_.clear();
    const bool usb = refresh_source_ == iptv::SourceKind::Custom && usb_playlist_path(refresh_url_);
    pending_network_ = usb ? iptv::http::Status::ok : platform::network_init();

    iptv::http::RequestHeaders headers{refresh_http_.user_agent.c_str(),
                                       refresh_http_.referrer.c_str()};
    headers.extra_headers = refresh_http_.extra_headers.c_str();
    headers.credential_origin = refresh_http_.url.c_str();
    const auto stopping = [this]() { return stop_requested_.load(std::memory_order_acquire); };
    if (pending_network_ == iptv::http::Status::ok && !stopping())
    {
        const iptv::http::RequestControl control{
            [](void *context) {
                return static_cast<const Model *>(context)->stop_requested_.load(
                    std::memory_order_acquire);
            },
            this, this};
        if (refresh_source_ == iptv::SourceKind::HDHomeRun ||
            refresh_source_ == iptv::SourceKind::Tvheadend)
        {
            pending_fetch_ =
                load_local_tv(refresh_local_, &pending_catalog_, &pending_report_, &control,
                              refresh_source_id_);
            refresh_count_.store(static_cast<unsigned>(pending_catalog_.size()),
                                 std::memory_order_relaxed);
        }
        else if (refresh_source_ == iptv::SourceKind::Portal)
        {
            PortalClient client(refresh_portal_, &control);
            const bool ok = client.load(&pending_catalog_, &pending_report_, &refresh_count_,
                                        refresh_source_id_);
            pending_fetch_.status =
                ok ? iptv::http::Status::ok : iptv::http::Status::request_failed;
            pending_account_message_ = client.error();
        }
        else if (refresh_source_ == iptv::SourceKind::Xtream)
        {
            // The sign-in and the categories are small and read whole.
            iptv::http::ListBuffer response =
                iptv::http::AllocateListBuffer(iptv::kMaxXtreamReplyBytes);
            std::string endpoint;
            std::vector<iptv::XtreamCategory> categories;
            iptv::XtreamAuth auth;
            bool reachable = true;
            const auto fetch = [&](std::string_view action)
            {
                if (!iptv::BuildXtreamApiUrl(refresh_account_, action, &endpoint))
                {
                    pending_account_ = iptv::XtreamStatus::invalid_argument;
                    return false;
                }
                pending_fetch_ =
                    fetch_via_hosts(&routes_, refresh_saved_source_id_, endpoint, response.data(),
                                    response.size(), response.max_bytes, &control, &headers);
                return pending_fetch_.status == iptv::http::Status::ok && !stopping();
            };
            pending_account_stage_ = "authentication";
            if (fetch(""))
            {
                pending_account_ = iptv::ParseXtreamAuth(
                    std::string_view(response.data(), pending_fetch_.bytes), &auth);
                if (auth.authenticated &&
                    (pending_account_ == iptv::XtreamStatus::ok ||
                     pending_account_ == iptv::XtreamStatus::account_inactive))
                    pending_account_info_ = {auth.expires_unix, auth.max_connections,
                                             static_cast<std::int64_t>(platform::unix_time())};
                if (pending_account_ != iptv::XtreamStatus::ok)
                    pending_account_message_ = auth.message;
                pending_server_hint_ = auth.server_hint;
            }
            else
            {
                reachable = false;
            }
            if (reachable && pending_account_ == iptv::XtreamStatus::ok)
            {
                pending_account_stage_ = "categories";
                if (fetch("get_live_categories"))
                    pending_account_ = iptv::ParseXtreamCategories(
                        std::string_view(response.data(), pending_fetch_.bytes), &categories);
                else
                    reachable = false;
            }
            response = {};
            if (reachable && pending_account_ == iptv::XtreamStatus::ok)
            {
                pending_account_stage_ = "live-streams";
                if (!iptv::BuildXtreamApiUrl(refresh_account_, "get_live_streams", &endpoint))
                {
                    pending_account_ = iptv::XtreamStatus::invalid_argument;
                }
                else
                {
                    iptv::XtreamStreamsParser parser(refresh_account_, categories,
                                                     refresh_source_id_, &pending_catalog_,
                                                     &pending_report_);
                    struct Receiver
                    {
                        Model *model;
                        iptv::XtreamStreamsParser *parser;
                    } receiver{this, &parser};
                    const iptv::http::ListSink sink{
                        [](void *context, const char *data, std::size_t bytes)
                        {
                            auto *to = static_cast<Receiver *>(context);
                            const bool read = to->parser->Feed(std::string_view(data, bytes));
                            to->model->refresh_count_.store(
                                static_cast<unsigned>(to->model->pending_catalog_.size()),
                                std::memory_order_relaxed);
                            // Enough once the catalog is full.
                            return read && !to->parser->full();
                        },
                        &receiver};
                    pending_fetch_ =
                        fetch_list_via_hosts(&routes_, refresh_saved_source_id_, endpoint, sink,
                                             iptv::kMaxXtreamResponseBytes, &control, &headers);
                    // Stopped by the parser: what it says is the answer.
                    if (pending_fetch_.status == iptv::http::Status::stopped)
                        pending_fetch_.status = iptv::http::Status::ok;
                    if (pending_fetch_.status == iptv::http::Status::ok && !stopping())
                        pending_account_ = parser.Finish();
                    else
                        pending_catalog_.Clear();
                }
            }
        }
        else
        {
            iptv::M3uParser parser(&pending_catalog_, refresh_source_id_, {}, &pending_report_);
            struct Receiver
            {
                Model *model;
                iptv::M3uParser *parser;
                std::size_t bytes = 0;
            } receiver{this, &parser};
            const iptv::http::ListSink sink{
                [](void *context, const char *data, std::size_t bytes)
                {
                    auto *to = static_cast<Receiver *>(context);
                    to->bytes += bytes;
                    if (!to->parser->Feed(std::string_view(data, bytes)))
                        return false;
                    const std::size_t channels = to->model->pending_catalog_.size();
                    to->model->refresh_count_.store(static_cast<unsigned>(channels),
                                                    std::memory_order_relaxed);
                    // Enough once the catalog is full, or when this is no playlist.
                    return !to->parser->full() &&
                           (channels != 0 || to->bytes < kPlaylistProbeBytes);
                },
                &receiver};
            pending_fetch_ =
                usb ? read_usb_playlist(refresh_url_, sink, &control, usb_root_)
                    : platform::fetch_list(refresh_url_.c_str(), sink, iptv::http::kMaxListBytes,
                                           &control, &headers);
            if (pending_fetch_.status == iptv::http::Status::stopped)
                pending_fetch_.status = pending_report_.input_too_large
                                            ? iptv::http::Status::response_too_large
                                            : iptv::http::Status::ok;
            if (pending_fetch_.status == iptv::http::Status::ok && !stopping())
                parser.Finish();
            else
                pending_catalog_.Clear();
        }
        if (!pending_catalog_.empty() && !stopping())
        {
            const CacheTurn turn(&cache_gate_, refresh_cache_path_, stopping);
            const iptv::StoreControl control{
                [](void *context) {
                    return static_cast<const Model *>(context)->stop_requested_.load(
                        std::memory_order_acquire);
                },
                this};
            iptv::StoreReport report;
            pending_saved_ =
                turn && iptv::SaveCatalog(refresh_cache_path_, pending_catalog_,
                                          {.control = &control}, &report) == iptv::StoreStatus::ok;
            diag::log("[save] channel list: %s; %zu titles; rows %u ms, commit %u ms, check %u "
                      "ms, swap %u ms",
                      pending_saved_ ? "done"
                      : stopping()   ? "ended early"
                                     : "failed",
                      pending_catalog_.size(), report.rows_ms, report.commit_ms, report.check_ms,
                      report.swap_ms);
            pending_index_.build(pending_catalog_);
        }
    }
    if (!usb && pending_network_ == iptv::http::Status::ok)
        platform::network_shutdown();
    refresh_done_.store(true, std::memory_order_release);
}

bool Model::join_refresh()
{
    if (refresh_thread_ == nullptr)
        return true;
    const int joined = [this]
    {
        const jobs::KnownStall known("join_refresh");
        return platform::thread_join(refresh_thread_);
    }();
    if (joined != 0)
    {
        if (!refresh_done_.load(std::memory_order_acquire))
            return false;
        const int detached = platform::thread_detach(refresh_thread_);
        std::fprintf(stderr, "[ProsperoTV] refresh join failed: %d; detach fallback: %d\n", joined,
                     detached);
    }
    refresh_thread_ = nullptr;
    return true;
}

// The account's last answer, without the account: for looking into a provider
// that will not sign in.
void Model::save_account_receipt() const
{
    const std::string target = path("prosperotv-xtream-receipt.txt");
    const std::string temporary = target + ".tmp";
    const jobs::DiskScope disk(jobs::Disk::small, "save_account_receipt");
    std::FILE *file = std::fopen(temporary.c_str(), "wb");
    if (file == nullptr)
        return;
    std::fprintf(
        file,
        "PROSPEROTV_XTREAM_RECEIPT_V1\n"
        "stage=%s\nnetwork_status=%u\nfetch_status=%u\nhttp_status=%d\n"
        "native_error=0x%08x\nresponse_bytes=%llu\nxtream_status=%u\n"
        "xtream_description=%s\nlines_seen=%u\naccepted=%u\nskipped=%u\nchannels=%llu\n",
        pending_account_stage_.empty() ? "none" : pending_account_stage_.c_str(),
        static_cast<unsigned>(pending_network_), static_cast<unsigned>(pending_fetch_.status),
        pending_fetch_.http_status, static_cast<unsigned>(pending_fetch_.native_error),
        static_cast<unsigned long long>(pending_fetch_.bytes),
        static_cast<unsigned>(pending_account_), iptv::XtreamStatusDescription(pending_account_),
        static_cast<unsigned>(pending_report_.lines_seen),
        static_cast<unsigned>(pending_report_.accepted),
        static_cast<unsigned>(pending_report_.skipped),
        static_cast<unsigned long long>(pending_catalog_.size()));
    const bool written = std::ferror(file) == 0 && std::fflush(file) == 0;
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed)
    {
        std::remove(temporary.c_str());
        return;
    }
    std::remove(target.c_str());
    if (std::rename(temporary.c_str(), target.c_str()) != 0)
        std::remove(temporary.c_str());
}

void Model::consume_refresh()
{
    if (refresh_thread_ == nullptr || !refresh_done_.load(std::memory_order_acquire))
        return;
    if (!join_refresh())
        return;
    refresh_done_.store(false, std::memory_order_relaxed);

    const bool account = refresh_source_ == iptv::SourceKind::Xtream;
    if (account)
        save_account_receipt();
    const auto *refreshed = saved_source(refresh_saved_source_id_);
    const bool account_info_ready = account && pending_account_info_.checked_unix && refreshed &&
                                    refreshed->kind == 2 &&
                                    refreshed->fingerprint == refresh_source_id_;
    if (account && !pending_server_hint_.empty() && refreshed)
        server_hints_[refresh_saved_source_id_] = std::move(pending_server_hint_);
    if (account_info_ready)
    {
        const bool saved =
            library_.save_account_info(refresh_saved_source_id_, pending_account_info_);
        if (saved)
            reload_sources();
        else
            for (auto &source : sources_)
                if (source.id == refresh_saved_source_id_)
                    source.account = pending_account_info_;
        ++revision_;
    }
    const bool success = pending_network_ == iptv::http::Status::ok &&
                         pending_fetch_.status == iptv::http::Status::ok &&
                         (!account || pending_account_ == iptv::XtreamStatus::ok) &&
                         !pending_catalog_.empty() &&
                         pending_index_.size() == pending_catalog_.size();
    const unsigned source = static_cast<unsigned>(refresh_source_);
    diag::event(
        "channel list update ended: source=%u success=%d network=%d fetch status=%d http=%d "
        "native=0x%08x bytes=%zu account=%d channels=%zu skipped=%zu more than held=%d saved=%d",
        source, success ? 1 : 0, static_cast<int>(pending_network_),
        static_cast<int>(pending_fetch_.status), pending_fetch_.http_status,
        static_cast<unsigned>(pending_fetch_.native_error), pending_fetch_.bytes,
        account ? static_cast<int>(pending_account_) : -1, pending_catalog_.size(),
        static_cast<std::size_t>(pending_report_.skipped), pending_report_.catalog_full ? 1 : 0,
        pending_saved_ ? 1 : 0);
    if (success)
    {
        catalog_ = std::move(pending_catalog_);
        index_ = std::move(pending_index_);
        catalog_loaded_ = true;
        playlist_cache_needs_refresh_ = false;
        catalog_failed_ = false;
        catalog_error_.clear();
        saved_unix_ = pending_saved_ ? platform::unix_time() : 0;
        {
            const jobs::KnownStall known("consume_refresh reads");
            const jobs::DiskScope disk(jobs::Disk::bulk, "LoadPlaybackResults");
            (void)iptv::LoadPlaybackResults(path("prosperotv-playback-history.sqlite3"),
                                            catalog_.source_id, &catalog_);
        }
        load_source_checks();
        adopt_catalog(false);
        next_guide_check_ = 0;
        if (has_failure_)
            failure_.can_retry = catalog_.Find(failure_.channel_id) != iptv::Catalog::npos;
        health_[source] = pending_saved_ ? SourceHealth::ready : SourceHealth::stale;
        const std::string count = group_digits(counts_.channels) + tr(" channels");
        set_status(pending_saved_ ? tr("Up to date") : tr("Not saved"),
                   pending_saved_ ? Level::ready : Level::warning);
        set_source_text(pending_saved_ ? tr("Up to date") : tr("Downloaded, but not saved"),
                        pending_saved_
                            ? count + tr(" from ") + source_name(refresh_source_) + "."
                            : count +
                                  tr(". The console's storage refused the copy, so it lasts until "
                                     "ProsperoTV is closed."));
        notify(pending_saved_ ? Level::ready : Level::warning, tr("Channel list updated"), count);
        if (pending_report_.catalog_full)
            notify(Level::warning, tr("This source has more channels than ProsperoTV holds"),
                   tr("Showing its first ") + group_digits(channel_count()) + ".");
    }
    else
    {
        const std::string problem =
            refresh_source_ == iptv::SourceKind::Portal && !pending_account_message_.empty()
                ? pending_account_message_
                : fetch_problem(pending_network_, pending_fetch_, account, pending_account_,
                                pending_account_message_, pending_report_.skipped);
        if (catalog_loaded_)
        {
            health_[source] = SourceHealth::stale;
            set_status(tr("Saved copy"), Level::warning);
            set_source_text(tr("The update failed"), problem + tr(" Showing the ") +
                                                         group_digits(counts_.channels) +
                                                         tr(" channels saved on this console."));
            notify(Level::warning, tr("The channel list could not be updated"), problem);
        }
        else
        {
            health_[source] = SourceHealth::error;
            set_status(tr("No channels"), Level::error);
            set_source_text(tr("The channel list could not be downloaded"), problem);
            catalog_failed_ = true;
            catalog_error_ = problem;
        }
    }
    if (account_info_ready)
        warn_account_expiry();
    pending_catalog_ = {};
    pending_index_.clear();
    refresh_count_.store(0, std::memory_order_relaxed);
    if (success && account)
        refetch_on_demand();
    if (refresh_queued_)
    {
        refresh_queued_ = false;
        refresh();
    }
}

std::vector<Model::SearchResult> Model::search_results(std::string_view query,
                                                       bool *truncated) const
{
    std::vector<SearchResult> rows;
    if (truncated)
        *truncated = false;
    if (query.empty())
        return rows;
    constexpr unsigned limit = 250;
    const auto source = source_id(active_source_);
    const auto append = [&](SearchResult row, unsigned &count)
    {
        if (count++ < limit)
            rows.push_back(std::move(row));
        else if (truncated)
            *truncated = true;
    };
    unsigned count = 0;
    for (unsigned at : index_.order)
    {
        if (!channel_visible(at))
            continue;
        const auto item = channel(at);
        const unsigned quality = index_.traits[at] & CatalogIndex::kQualityMask;
        if ((quality_ != kQualityAny && quality_ != quality) ||
            !matches_channel_filters(item, country_, category_, language_))
            continue;
        if (matches_query(item, query, quality))
            append({SearchResult::Kind::channel, std::string(item.id), std::string(item.name),
                    std::string(item.group_title), 0, source},
                   count);
        if (count > limit)
            break;
    }
    for (const auto *library : {&search_movies_, &search_shows_})
    {
        if (!searching_)
            break;
        count = 0;
        for (unsigned i = 0; i < library->catalog().size(); ++i)
        {
            const auto item = library->catalog()[i];
            if (!search_vod_allowed(item) || !contains_nocase(item.name, query))
                continue;
            append(
                {library == &search_movies_ ? SearchResult::Kind::movie : SearchResult::Kind::show,
                 std::string(item.id), std::string(item.name), std::string(item.group_title), 0,
                 source},
                count);
            if (count > limit)
                break;
        }
    }
    count = 0;
    for (unsigned at : index_.order)
    {
        if (!channel_visible(at))
            continue;
        const auto item = channel(at);
        for (const auto &programme : guide_.programmes(item.id))
        {
            if (!contains_nocase(programme.title, query))
                continue;
            append({SearchResult::Kind::programme, std::string(item.id), programme.title,
                    std::string(item.name) + " / " + programme_time(programme.start, true),
                    programme.start, source},
                   count);
            if (count > limit)
                break;
        }
        if (count > limit)
            break;
    }
    if (searching_)
    {
        if (const auto *active = saved_source(selected_source_id_))
            for (auto &row : rows)
            {
                row.saved_source_id = selected_source_id_;
                row.source_name = active->name;
            }
        if (query == discovery_query_)
        {
            // Read each provider's current rules once for this result refresh.
            std::map<std::uint64_t, DiscoverySource> policies;
            for (const auto &match : discovery_matches_)
            {
                auto [policy, inserted] = policies.try_emplace(match.result.source_id);
                if (inserted)
                    policy->second = discovery_policy(match.result.source_id);
                if (discovery_allowed(match, &policy->second) &&
                    (match.result.kind != SearchResult::Kind::channel ||
                     ((quality_ == kQualityAny || quality_ == quality_of(match.item)) &&
                      matches_channel_filters(match.item, country_, category_, language_))))
                    rows.push_back(match.result);
            }
        }
        if (truncated)
            *truncated |= discovery_truncated_;
        unsigned counts[4]{};
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [&](const SearchResult &row)
                                  {
                                      if (++counts[static_cast<unsigned>(row.kind)] <= limit)
                                          return false;
                                      if (truncated)
                                          *truncated = true;
                                      return true;
                                  }),
                   rows.end());
    }
    return rows;
}

} // namespace ptv
