// ProsperoTV - The app without its screens: sources, catalog, filters, favorites.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/model.hpp"
#include "iptv_origin.h"
#include "tv/usb_playlist.hpp"
#include "tv/category_path.hpp"

#include "iptv_store.h"
#include "tv/diag.hpp"
#include "tv/persisted_keys.hpp"
#include "tv/platform.hpp"
#include "tv/local_tv.hpp"
#include "tv/stream_sniff.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <string_view>
#include <utility>

namespace ptv
{

namespace
{

// The first source slot once held a third-party list; it is now the place of
// no source at all, kept so the numbers of the others and their saved data stay.
constexpr std::uint64_t kBuiltInSourceId = UINT64_C(0x4e4f4e45);
// An address that is not a playlist can send anything for as long as it likes:
// this much with not one channel in it, and the download is given up.
constexpr std::size_t kPlaylistProbeBytes = 1024u * 1024u;
// What a channel is to its user, in one byte beside the index's.
constexpr std::uint8_t kFavoriteMark = 0x01;
constexpr std::uint8_t kRecentMark = 0x02;

constexpr unsigned kCustom = static_cast<unsigned>(iptv::SourceKind::Custom);
constexpr unsigned kXtream = static_cast<unsigned>(iptv::SourceKind::Xtream);

using Line = StatusLine<ModelStatus>;

Line source_name(iptv::SourceKind source)
{
    switch (source)
    {
    case iptv::SourceKind::Custom:
        return say(ModelStatus::source_playlist);
    case iptv::SourceKind::Xtream:
        return say(ModelStatus::source_xtream);
    case iptv::SourceKind::Portal:
        return say(ModelStatus::source_portal);
    case iptv::SourceKind::HDHomeRun:
        return say(ModelStatus::source_hdhomerun);
    case iptv::SourceKind::Tvheadend:
        return say(ModelStatus::source_tvheadend);
    case iptv::SourceKind::BuiltIn:
        break;
    }
    return say(ModelStatus::source_none);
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
Line fetch_problem(iptv::http::Status network, const iptv::http::FetchResult &fetch, bool account,
                   iptv::XtreamStatus account_status, const std::string &account_message,
                   std::size_t skipped)
{
    using iptv::http::Status;
    if (network != Status::ok)
        return say(ModelStatus::problem_network);
    if (account && account_status != iptv::XtreamStatus::ok)
    {
        std::string text = iptv::XtreamStatusDescription(account_status);
        if (!account_message.empty())
            text += ": " + account_message.substr(0, 96);
        return say(ModelStatus::verbatim, {text + "."});
    }
    switch (fetch.status)
    {
    case Status::ok:
        return say(ModelStatus::problem_no_playable,
                   {std::to_string(static_cast<unsigned>(skipped))});
    case Status::http_status_error:
        return say(ModelStatus::problem_http, {std::to_string(fetch.http_status)});
    case Status::deadline_exceeded:
        return say(ModelStatus::problem_timeout);
    case Status::response_too_large:
        return say(ModelStatus::problem_too_large);
    case Status::unsupported_url:
    case Status::invalid_argument:
        return say(ModelStatus::problem_address);
    case Status::redirect_error:
        return say(ModelStatus::problem_redirect);
    case Status::cancelled:
        return say(ModelStatus::problem_stopped);
    default:
        return say(ModelStatus::problem_unreachable, {std::to_string(fetch.native_error)});
    }
}

// The problem as the interface says it: a code goes to the log only.
Line without_code(const Line &problem)
{
    if (problem.code == ModelStatus::problem_http)
        return say(ModelStatus::problem_refused);
    if (problem.code == ModelStatus::problem_unreachable)
        return say(ModelStatus::problem_no_answer);
    return problem;
}

} // namespace

Model::Model(std::string data_dir, std::string cache_dir)
    : data_dir_(std::move(data_dir)), cache_dir_(std::move(cache_dir))
{
    if (cache_dir_.empty())
        cache_dir_ = data_dir_;
    health_.fill(SourceHealth::empty);
    for (auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        library->set_shared(&routes_, &cache_gate_, &jobs_, &interrupted_saves_);
    home_series_.set_job_class(jobs::JobClass::home_episode);
    search_movies_.set_job_class(jobs::JobClass::search);
    search_shows_.set_job_class(jobs::JobClass::search);
    form_.set_profile(data_dir_); // one Model per profile: its folder names it
}

Model::~Model()
{
    const jobs::AllowBlocking teardown("~Model");
    cancel_source_check();
    recorder_.cancel();
    release_workers();
    jobs_.shutdown();
    write_check_batches();
    // Every job has ended. What this puts away goes to the free worker, which ~Scheduler waits
    // for.
    (void)settle_closing();
}

void Model::shutdown()
{
    jobs_.shutdown();
    write_check_batches(); // what the check had not handed to a job yet
}

std::string Model::path(const char *name) const
{
    return data_dir_ + "/" + name;
}

SourcePaths SourcePaths::of(const std::string &cache_dir, std::int64_t row, iptv::SourceKind kind)
{
    const auto numbered = "/prosperotv-source-" + std::to_string(row) + ".sqlite3";
    const char *name = "/prosperotv-catalog.sqlite3";
    if (row > 3)
        name = numbered.c_str();
    else
        switch (kind)
        {
        case iptv::SourceKind::Custom:
            name = "/prosperotv-custom-catalog.sqlite3";
            break;
        case iptv::SourceKind::Xtream:
            name = "/prosperotv-xtream-catalog.sqlite3";
            break;
        case iptv::SourceKind::Portal:
            name = "/prosperotv-source-4.sqlite3";
            break;
        case iptv::SourceKind::HDHomeRun:
        case iptv::SourceKind::Tvheadend:
            name = numbered.c_str();
            break;
        case iptv::SourceKind::BuiltIn:
            break;
        }
    SourcePaths paths;
    paths.catalog = cache_dir + name;
    paths.guide = paths.catalog + ".guide.sqlite3";
    paths.checks = paths.catalog + ".checks.sqlite3";
    return paths;
}
std::string SourcePaths::vod(VodKind kind, std::string_view series) const
{
    return vod_cache_file(catalog, kind, series);
}
std::string SourcePaths::prefix() const
{
    return catalog + ".";
}

SourcePaths Model::paths() const
{
    return SourcePaths::of(cache_dir_, selected_source_id_, active_source_);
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

void Model::set_status(ModelStatus label, Level level)
{
    status_ = label;
    level_ = level;
}

void Model::set_source_text(Line title, Line detail)
{
    source_title_ = std::move(title);
    source_detail_ = std::move(detail);
}

void Model::notify(Level level, NoticeCode code, std::vector<std::string> args,
                   std::vector<Line> lines)
{
    // The interface shows a few at a time; a burst keeps its newest.
    if (notices_.size() >= 8)
        notices_.erase(notices_.begin());
    Notice notice;
    notice.level = level;
    notice.code = code;
    notice.args = std::move(args);
    notice.lines = std::move(lines);
    notice.source = selected_source_id_;
    notices_.push_back(std::move(notice));
}

// ---- one menu session ------------------------------------------------------

bool Model::open()
{
    const bool first = !opened_once_;
    opened_once_ = true;

    (void)settle_closing(); // what the last close() cut and has ended since, before the reads
    jobs_.open();
    refresh_again_ = false;
    const bool requeue = std::exchange(refresh_requeue_, false);
    play_requested_ = false;
    play_request_ = {};
    catalog_failed_ = false;
    catalog_error_ = {};

    if (!programme_jobs_.open(path("prosperotv-programmes.sqlite3")))
        notify(Level::error, NoticeCode::schedules_not_opened);
    if (first)
    {
        if (!parental_.load(path("prosperotv-parental-v1.txt")))
            notify(Level::error, NoticeCode::parental_unreadable);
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
    else if (catalog_loaded_ && saved_after_close_ != paths().catalog)
    {
        // The catalog is still in memory: only what the last channel changed
        // is read again.
        {
            // Back from playback, until L4 gives it a loading state.
            const jobs::KnownStall known("Model::open reads");
            {
                const jobs::DiskScope disk(jobs::Disk::bulk, "LoadPlaybackResults");
                (void)iptv::LoadPlaybackResults(path("prosperotv-playback-history.sqlite3"),
                                                catalog_.source_id, &catalog_);
            }
            load_source_checks("Model::open reads");
        }
        mark_visibility();
        mark_lists();
        recount_groups();
        rebuild_visible();
    }
    else
    {
        load_cache(); // nothing in memory, or a newer list was saved as the menu closed
    }
    saved_after_close_.clear();

    if (!is_set_up(active_source_))
    {
        set_status(ModelStatus::no_source, Level::ready);
        set_source_text(say(ModelStatus::no_channels_yet), say(ModelStatus::add_source));
        return true;
    }
    const bool fresh = !refresh_needed();
    if (catalog_loaded_)
    {
        set_status(ModelStatus::saved_copy, Level::ready);
        set_source_text(say(ModelStatus::showing_saved_copy),
                        say(fresh ? ModelStatus::copy_fresh : ModelStatus::copy_stale));
    }
    else
    {
        set_status(ModelStatus::loading, Level::busy);
        set_source_text(say(ModelStatus::downloading_list), say(ModelStatus::first_download));
    }
    // The viewer's own Update, stopped by playback, is asked for again.
    if (!fresh || requeue)
        refresh(requeue);
    return true;
}

void Model::close()
{
    ++closes_;
    clear_usb_waits(); // no import or source switch in playback
    cancel_source_check();
    (void)viewing_tick(false);
    clear_pin();
    // Counted once however often it closes before it settles: the lists are stopped by then.
    const auto unfinished = [&](VodKind kind)
    {
        if (std::find(closing_unfinished_.begin(), closing_unfinished_.end(), kind) ==
            closing_unfinished_.end())
            closing_unfinished_.push_back(kind);
    };
    if (vod_refetching_ >= 0)
        unfinished(static_cast<VodKind>(vod_refetching_));
    for (const auto *library : {&vod_, &search_movies_, &search_shows_})
        if ((library->downloading() || library->list_requested()) &&
            library->kind() != VodKind::episodes)
            unfinished(library->kind());
    if (!closing_)
        saved_closing_ = {};
    closing_ = true;
    refresh_requeue_ = refresh_asked_ && (refresh_job_ || refresh_again_);
    if (auto refresh = stop_refresh())
        closing_refreshes_.push_back(std::move(refresh));
    release_workers();
    jobs_.close(); // every save ends early and keeps the old file; nothing waits for it here
    text_wanted_.reset();
    text_open_ = 0;
    if (health_[static_cast<unsigned>(active_source_)] == SourceHealth::refreshing)
        health_[static_cast<unsigned>(active_source_)] =
            catalog_loaded_ ? SourceHealth::cached : SourceHealth::saved;
    refresh_again_ = false;
    leave_form(); // the draft outlives playback
    flush_host_health(true);
    const auto stats = jobs_.stats();
    diag::log("[jobs] closing: running=%u stopping=%u", stats.running, stats.stopping);
}

bool Model::settle()
{
    jobs_.poll();
    pump_check_flushes(); // the closing check's results, written on through playback
    return settle_closing();
}
// Once what close() cut has ended: a refresh that saved is read at the next open, and the lists
// it ended are queued again, once.
bool Model::settle_closing()
{
    if (!closing_)
        return true;
    bool clear = reap_workers();
    for (const auto &refresh : closing_refreshes_)
        clear &= refresh->ended();
    if (!clear)
        return false;
    for (auto &refresh : std::exchange(closing_refreshes_, {}))
    {
        // Never taken in from memory: a save that completed is read from its file.
        if (refresh->saved)
            saved_after_close_ = refresh->cache_path;
        put_away(std::move(refresh));
    }
    take_saved_lists();
    requeue_interrupted(std::exchange(closing_unfinished_, {}));
    closing_ = false;
    // Open already: the list in memory stands until the next open() reads the newer file, never
    // in the middle of browsing.
    return true;
}

bool Model::settle_for_player(unsigned budget_ms)
{
    // No menu frame exists now: the display is closed, or the menu was not opened.
    const jobs::AllowBlocking starting("player start");
    const auto started = platform::monotonic_us();
    const auto heap_before = platform::heap_live_bytes();
    bool ready = false;
    // Counted too: a clock a test holds still must not keep the player waiting for ever.
    for (unsigned slept_ms = 0;; slept_ms += 10)
    {
        (void)settle();
        const auto live = platform::heap_live_bytes();
        const auto capacity = platform::heap_capacity_bytes();
        const bool room = capacity > live && capacity - live >= kPlayerNeed;
        // Art jobs let go hold at most what they reserved: waited for only while ending them
        // could make the room, as big results are while the heap is short.
        const bool art = jobs_.alive(jobs::JobClass::art) != 0 &&
                         capacity + jobs_.reserved_bytes() > live &&
                         capacity + jobs_.reserved_bytes() - live >= kPlayerNeed;
        const bool big =
            jobs_.alive_with(&jobs::ClassInfo::big_results) != 0 || jobs_.freeing() || art;
        if (jobs_.alive_with(&jobs::ClassInfo::decoder) == 0 && (!big || room))
        {
            ready = true;
            break;
        }
        if (slept_ms >= budget_ms ||
            platform::monotonic_us() - started >= std::uint64_t{budget_ms} * 1000u)
            break;
        platform::sleep_ms(10);
    }
    diag::log("%s[jobs] player start: waited %u ms, heap %zu->%zu MB, alive %u (%s)",
              ready ? "" : "[stall] ",
              static_cast<unsigned>((platform::monotonic_us() - started) / 1000u),
              heap_before >> 20, platform::heap_live_bytes() >> 20, jobs_.alive(),
              jobs_.alive_names().c_str());
    decoder_left_ = jobs_.alive_with(&jobs::ClassInfo::decoder) != 0;
    return ready;
}
Model::DecoderRetry Model::retry_decoder_open(bool decoder_open_failed)
{
    if (!decoder_left_)
        return DecoderRetry::none;
    if (jobs_.alive_with(&jobs::ClassInfo::decoder) == 0)
    {
        decoder_left_ = false; // it ended: the address failed on its own
        return DecoderRetry::none;
    }
    if (!decoder_open_failed)
        return DecoderRetry::none;
    decoder_left_ = false;
    const jobs::AllowBlocking starting("decoder retry");
    const auto started = platform::monotonic_us();
    for (unsigned slept_ms = 0; slept_ms < 250; slept_ms += 10)
    {
        (void)settle();
        if (jobs_.alive_with(&jobs::ClassInfo::decoder) == 0 ||
            platform::monotonic_us() - started >= 250000u)
            break;
        platform::sleep_ms(10);
    }
    const auto left = jobs_.alive_with(&jobs::ClassInfo::decoder);
    diag::log("%s[jobs] decoder retry: waited %u ms, decoders alive %u (%s)%s",
              left != 0 ? "[stall] " : "",
              static_cast<unsigned>((platform::monotonic_us() - started) / 1000u), left,
              jobs_.alive_names().c_str(), left != 0 ? ": the attempt ends" : "");
    if (left == 0)
        return DecoderRetry::again;
    notify(Level::warning, NoticeCode::picture_closing);
    return DecoderRetry::stuck;
}

void Model::begin_storage()
{
    storage_cut_ = recorder_.active() ? recording_job_ : 0;
    recorder_.cancel();
    close();
    jobs_.hold_admission(true);
    jobs_.interrupt(); // queued ones too
    storage_wait_ = true;
    storage_logged_us_ = platform::monotonic_us();
}
bool Model::poll_storage()
{
    (void)settle();
    // A removal still queued counts, and check results not yet written. A USB scan let go for a
    // drive that does not answer does not: it reads no file of the app's.
    const unsigned slow = usb_slow_alive() ? 1u : 0u;
    if (jobs_.alive() == slow && !removing_files() && !check_flush_ && check_batches_.empty())
        return true;
    if (const auto now = platform::monotonic_us(); now - storage_logged_us_ >= 5000000u)
    {
        storage_logged_us_ = now;
        diag::log("[jobs] storage waits for %s", jobs_.alive_names().c_str());
    }
    return false;
}
void Model::cancel_storage()
{
    // The recording stopped for it records on, into a new file.
    if (const auto cut = std::exchange(storage_cut_, 0); cut != 0)
    {
        if (cut == recording_job_)
            restart_recording_ = cut;
        else if (programme_on(cut))
            (void)programme_jobs_.restart(cut);
    }
    next_job_check_ = 0; // and what came due meanwhile is looked at now
    storage_wait_ = false;
    jobs_.hold_admission(false);
    (void)open();
}

// After begin_storage() and poll_storage(): nothing is alive.
bool Model::close_for_storage()
{
    if (!storage_wait_ || jobs_.alive() != 0)
    {
        diag::log("[stall] [jobs] storage refused: %s, alive %u (%s)",
                  storage_wait_ ? "still running" : "not begun", jobs_.alive(),
                  jobs_.alive_names().c_str());
        return false;
    }
    storage_cut_ = 0;
    if (recording_job_ != 0)
    {
        recorder_.finish();
        programme_jobs_.finish(recording_job_, recorder_.succeeded() ? 2 : 3, recorder_.result());
        recording_job_ = 0;
    }
    storage_wait_ = false;
    const bool programmes_closed = programme_jobs_.close();
    const bool library_closed = library_.close();
    return programmes_closed && library_closed;
}

void Model::poll()
{
    const diag::Section timed("frame: model poll");
    if (observe_due_) // a frame has said "Saving the channel list…"
    {
        observe_history();
        recount_groups();
        rebuild_visible();
    }
    if (categories_unread_ && platform::monotonic_us() >= next_category_read_us_)
    {
        read_category_settings(); // locked until it reads
        if (!categories_unread_)
            parental_changed();
    }
    poll_programme_jobs();
    poll_source_check();
    check_sleep_timer();
    consume_refresh();
    (void)settle_closing();
    poll_probe();
    flush_host_health(false);
    for (auto &removal : removals_)
        if (removal->ended())
            jobs_.dispose(std::exchange(removal, {}));
    std::erase(removals_, nullptr);
    (void)reap_workers();
    // A running guide is let go by Model::cancel_running; this drops a queued one and takes in
    // one that ended.
    if ((home_waiting_ || vod_.requested() || search_pending()) && !refreshing() &&
        !(guide_job_ && guide_job_->running()))
        stop_guide();
    poll_home_playback();
    (void)refresh_started_ms(); // a wait that ended unread starts afresh next time
    (void)channels_started_ms();
    (void)vod_started_ms();
    if (vod_.list_requested())
        vod_cancelled_.clear(); // asked for again
    (void)home_play_started_ms();
    poll_discovery();
    poll_refetch();
    poll_libraries();
    poll_reads(); // before poll_guide, which waits for the saved guide
    if (!home_waiting_ && !vod_.busy() && !vod_.requested() && !search_busy() && !search_pending())
        poll_guide();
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
    // The queued download, once every worker let go has left the network and its memory.
    if (refresh_job_ && refresh_job_->queued() && !refresh_wait_told_)
        if (const auto wait = waiting_for(); wait != VodWait::download)
        {
            refresh_wait_told_ = true;
            set_source_text(say(ModelStatus::update_not_started_yet),
                            say(wait == VodWait::saving ? ModelStatus::wait_saving
                                                        : ModelStatus::wait_stopping));
        }
}

// ---- the workers ----
// The network is one turn for the app's own downloads, the workers let go included; a preview,
// a portal link and a recording have connections of their own. It is handed out here and in the
// start of each job, in this order: the channel list, an episode for Home, On Demand, search and
// the refetch (films, then shows), the guide, the address checks. A worker leaves it before it
// asks for a cache file's turn (CacheGate), so a long save keeps nobody off the network.
bool Model::network_free(const VodLibrary *except) const
{
    return !refreshing() && jobs_.view().network_free(except); // a library's jobs carry it as tag
}
VodWait Model::waiting_for() const
{
    for (const auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        if (const auto wait = library->retired_wait(); wait != VodWait::download)
            return wait;
    if (!guide_retired_.empty())
        return guide_retired_.front()->on_network() ? VodWait::stopping : VodWait::saving;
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
                      : guide_job_ && (guide_job_->running() || guide_job_->ran())
                          ? VodWait::guide
                          : VodWait::download;
    // Each queues what is due; Model::admit lets it in at its turn (library_turn).
    for (auto *library : {&vod_, &search_movies_, &search_shows_})
    {
        library->set_wait(wait);
        library->poll();
    }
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
    bool clear = !jobs_.freeing();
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
    jobs_.interrupt(prefix); // the libraries', the guide's and the channel list's, queued or not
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
void Model::refetch_on_demand(iptv::SourceKind refreshed)
{
    if (refreshed != active_source_ || active_source_ != iptv::SourceKind::Xtream ||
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
    stop_guide();
    drop_unsaved_guide();
    guide_ = {};
    guide_status_ = ModelStatus::none; // until this source's saved guide is read
    drop_guide_load();
    guide_reread_us_ = guide_unrun_ = 0;
    guide_read_after_save_ = false;
    guide_status_due_ = true;
    next_guide_check_ = 0;
    const std::uint64_t wanted = source_id(active_source_);
    {
        // The source switch's reads, until L4 gives it a loading state.
        const jobs::KnownStall known("load_cache");
        iptv::Catalog cached;
        iptv::StoreReport report;
        const iptv::StoreStatus status = [&]
        {
            const jobs::DiskScope disk(jobs::Disk::bulk, "LoadCatalog");
            return iptv::LoadCatalog(paths().catalog, &cached, {}, &report);
        }();
        catalog_loaded_ = status == iptv::StoreStatus::ok && report.catalog_version >= 5 &&
                          cached.source_id == wanted && !cached.empty() &&
                          active_source_ != iptv::SourceKind::BuiltIn;
        playlist_cache_needs_refresh_ = catalog_loaded_ &&
                                        active_source_ == iptv::SourceKind::Custom &&
                                        report.catalog_version < 6;
        catalog_ = catalog_loaded_ ? std::move(cached) : iptv::Catalog{};
        saved_unix_ = catalog_loaded_ ? report.saved_unix : 0;
        if (catalog_loaded_)
        {
            const jobs::DiskScope disk(jobs::Disk::bulk, "LoadPlaybackResults");
            (void)iptv::LoadPlaybackResults(path("prosperotv-playback-history.sqlite3"), wanted,
                                            &catalog_);
        }
        load_source_checks("load_cache");
    }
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

// Takes in what the disk jobs read, each once it has ended.
void Model::poll_reads()
{
    take_guide_load();
    take_counts();
    take_usb_scan();
}
bool Model::reading() const
{
    return observe_due_ || guide_load_ || guide_read_frames_ > 0 || count_jobs_[0] ||
           count_jobs_[1] || lookup_ || usb_scan_ || check_flush_ || !check_batches_.empty();
}

// New live channels noted as seen, then the history read by catalog position; only when the
// channel set or order changed. Pinned on the UI thread (§6): its exit is L4's single library
// writer (4e2).
void Model::observe_history()
{
    const auto mix = [](std::uint64_t value)
    {
        value += 0x9e3779b97f4a7c15ull;
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
        return value ^ (value >> 31);
    };
    std::uint64_t set = 0, order = 1469598103934665603ull, live = 0;
    for (std::size_t i = 0; i < catalog_.size(); ++i)
    {
        const auto channel = catalog_[i];
        std::uint64_t id = 1469598103934665603ull;
        for (const char c : channel.id)
            id = (id ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        order = mix(order ^ id);
        if (channel.media_kind == iptv::MediaKind::live)
        {
            set += mix(id); // the same in any order
            ++live;
        }
    }
    const auto source = static_cast<std::uint64_t>(selected_source_id_);
    set = mix(set ^ mix(live) ^ mix(source + 1)) | 1;
    order = mix(order ^ mix(source + 1)) | 1;
    if (set == observed_set_ && order == observed_order_)
    {
        observe_due_ = false;
        return;
    }
    if (set != observed_set_ && live >= kSlowObserve && !observe_due_)
    {
        // A long write: one frame says so first (poll() does it next).
        observe_due_ = true;
        notify(Level::busy, NoticeCode::saving_channel_list, {});
        if (!channel_history_.empty()) // by the old catalog's positions
            jobs_.dispose(
                std::make_shared<const std::vector<ChannelHistory>>(std::move(channel_history_)));
        channel_history_.clear();
        ++revision_;
        return;
    }
    observe_due_ = false;
    const jobs::KnownStall known("observe_channels");
    bool noted = set == observed_set_;
    if (!noted)
        noted = catalog_.empty() ||
                library_.observe_channels(selected_source_id_, catalog_, platform::unix_time());
    if (!channel_history_.empty())
        jobs_.dispose(
            std::make_shared<const std::vector<ChannelHistory>>(std::move(channel_history_)));
    channel_history_ = library_.channel_history(selected_source_id_, catalog_);
    observed_set_ = noted && library_.ready() ? set : 0;
    observed_order_ = observed_set_ != 0 ? order : 0;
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
    observe_history();
    read_category_settings();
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
    ++lists_revision_;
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
        // Live TV's category chip; Favorites is a list of its own, narrowed by a search only.
        // Search covers every category, as its own Category list says.
        if (!provider_category_.empty() && group_ != Group::favorites && !searching_)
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
                 !guide().matches_now(channel.id, query_, guide_time)))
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
    name_ordered_ = !ranked && saved_order.empty();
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
    const std::string next(utf8_head(query, kSearchBytes - 1u));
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
    return (!provider_category_.empty() && group_ != Group::favorites) || !query_.empty() ||
           !country_.empty() || !category_.empty() || !language_.empty() || quality_ != kQualityAny;
}

void Model::clear_filters()
{
    if (!filtering())
        return;
    withdraw_text(TextField::channel_search);
    query_.clear();
    if (group_ != Group::favorites) // Live TV's chip, which Favorites leaves alone
        provider_category_.clear();
    country_.clear();
    category_.clear();
    language_.clear();
    quality_ = kQualityAny;
    rebuild_visible();
}

bool Model::narrowed() const
{
    return !query_.empty() || !country_.empty() || !category_.empty() || !language_.empty() ||
           quality_ != kQualityAny;
}

void Model::clear_narrowing()
{
    if (!narrowed())
        return;
    withdraw_text(TextField::channel_search);
    query_.clear();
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
        notify(Level::warning, NoticeCode::keyboard_unavailable);
        return false;
    }
    want_text(text_request(TextField::channel_search, "Search channels or programs on now",
                           "Channel or program title", query_));
    return true;
}

// ---- the keyboard's answers --------------------------------------------------

void Model::want_text(TextRequest request)
{
    request.id = ++text_ids_;
    if (request.id >= 0x80000000u) // the sheets' ids start there
        request.id = text_ids_ = 1;
    text_open_ = 0; // a newer question replaces an open one
    text_wanted_ = std::move(request);
}

void Model::withdraw_text(TextField field)
{
    if (text_wanted_ && text_wanted_->field == field)
        text_wanted_.reset();
    if (text_open_ != 0 && text_field_ == field)
        text_open_ = 0;
}

std::optional<TextRequest> Model::text_wanted()
{
    if (!text_wanted_)
        return std::nullopt;
    text_open_ = text_wanted_->id;
    text_field_ = text_wanted_->field;
    return std::exchange(text_wanted_, std::nullopt);
}

void Model::text_answered(std::uint32_t id, std::string text)
{
    if (id == 0 || id != text_open_)
        return;
    text_open_ = 0;
    switch (text_field_)
    {
    case TextField::channel_search:
        set_query(text);
        break;
    case TextField::guide_url:
        if (!set_guide_url(guide_edit_source_, text))
            notify(Level::error, NoticeCode::guide_url_not_saved);
        break;
    case TextField::guide_mapping:
        if (guide_edit_source_ != selected_source_id_ ||
            !set_guide_mapping(guide_edit_channel_, text))
            notify(Level::error, NoticeCode::guide_match_not_saved);
        break;
    case TextField::parent_pin:
        answer_pin(text);
        break;
    default:
        if (FormFlow::form_field(text_field_) && form_.open() && form_.field() == text_field_)
            answer_form(text);
        break;
    }
    wipe_text(text);
}

void Model::text_cancelled(std::uint32_t id)
{
    if (id == 0 || id != text_open_)
        return;
    text_open_ = 0;
    if (text_field_ == TextField::parent_pin)
        clear_pin();
    else if (FormFlow::form_field(text_field_) && form_.open() && form_.field() == text_field_)
    {
        // Back on the keyboard leaves at once, with a draft; from a fixed value, to the sheet.
        if (form_.fixing())
            form_.unfix();
        else
            leave_form();
    }
}

void Model::text_unavailable(std::uint32_t id)
{
    if (id == 0 || id != text_open_)
        return;
    if (FormFlow::form_field(text_field_) && form_.open())
        notify(Level::warning, NoticeCode::keyboard_unavailable);
    text_cancelled(id);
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

bool Model::channel_locked(std::string_view channel_id) const
{
    const auto index = catalog_.Find(channel_id);
    if (index >= catalog_.size() || parental_.unlocked())
        return false;
    return !content_allowed(this->channel(static_cast<unsigned>(index)));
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
        notify(Level::warning, NoticeCode::last_channel_not_saved);
    mark_lists();
    // Recent may have had none: its chip turns on. Counted from its few ids, not the catalog.
    unsigned recent = 0;
    for (const auto &id : user_.recent_channel_ids)
        if (const auto at = catalog_.Find(id); at < marks_.size() && (marks_[at] & 4u) == 0)
            ++recent;
    group_sizes_[static_cast<unsigned>(Group::recent)] = recent;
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
        // As the row now reads (record_watch's UPDATE), without reading it again.
        if (index < channel_history_.size())
            channel_history_[index].watches =
                std::min<std::int64_t>(channel_history_[index].watches + 1, 2147483647);
        ++lists_revision_; // Most watched may have had none: its chip turns on
        recount_groups();
        rebuild_visible();
    }
}

void Model::report_playback_failure(const char *channel_id, const char *channel_name, int result,
                                    unsigned attempts, const char *detail, bool numbered_episode)
{
    diag::event("playback failed: \"%s\" id=%s result=%d",
                channel_name != nullptr ? channel_name : "",
                channel_id != nullptr ? channel_id : "", result);
    if (result >= 0)
        return;
    failure_ = {};
    failure_.channel_id = channel_id != nullptr ? channel_id : "";
    failure_.channel_name = channel_name != nullptr ? channel_name : "";
    failure_.reason = detail != nullptr ? detail : "";
    failure_.attempts = attempts;
    failure_.numbered_episode = numbered_episode;
    failure_.can_retry = catalog_.Find(failure_.channel_id) != iptv::Catalog::npos;
    has_failure_ = true;
    std::fprintf(stderr, "[ProsperoTV][player] channel=%s result=%d attempts=%u reason=%s\n",
                 failure_.channel_id.c_str(), result, attempts,
                 failure_.reason.empty() ? "(none)" : failure_.reason.c_str());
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
                is_set_up(source) ? 1 : 0, refresh_running() ? 1 : 0);
    if (refresh_running())
    {
        notify(Level::warning, NoticeCode::update_running_source);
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
        notify(Level::warning, NoticeCode::choice_not_saved);
    else if (changed)
        notify(Level::ready, NoticeCode::now_using, {},
               {say(ModelStatus::now_using_source, {}, {source_name(source)})});
    set_source_text(say(ModelStatus::using_source, {}, {source_name(source)}),
                    say(catalog_loaded_ ? ModelStatus::saved_while_downloading
                                        : ModelStatus::nothing_saved_downloading));
    refresh();
}

void Model::edit_source(iptv::SourceKind source, bool asked)
{
    if (!require_parent() || text_busy())
        return;
    if (source == iptv::SourceKind::BuiltIn)
        return;
    if (refresh_running())
    {
        notify(Level::warning, NoticeCode::update_running_edit);
        return;
    }
    if (!keyboard_ready_)
    {
        notify(Level::warning, NoticeCode::keyboard_unavailable);
        return;
    }
    const std::int64_t id = static_cast<int>(source) + 1;
    // A draft waits for the person to come back to it, never for a download.
    const FormKind kind = source == iptv::SourceKind::HDHomeRun   ? FormKind::hdhomerun
                          : source == iptv::SourceKind::Tvheadend ? FormKind::tvheadend
                          : source == iptv::SourceKind::Portal    ? FormKind::portal
                          : source == iptv::SourceKind::Custom    ? FormKind::playlist
                                                                  : FormKind::xtream;
    if (!asked && form_.draft(kind, id))
        return;
    if (source == iptv::SourceKind::HDHomeRun || source == iptv::SourceKind::Tvheadend)
    {
        local_form_ = local_source_;
        local_form_.kind = static_cast<int>(source);
        start_form(source == iptv::SourceKind::HDHomeRun ? FormKind::hdhomerun
                                                         : FormKind::tvheadend,
                   id, {local_form_.url, local_form_.username});
    }
    else if (source == iptv::SourceKind::Portal)
        start_form(FormKind::portal, id, {portal_.url, portal_.mac});
    else if (source == iptv::SourceKind::Custom)
        start_form(FormKind::playlist, id, {custom_url_});
    else
        start_form(FormKind::xtream, id, {xtream_.server_url, xtream_.username});
}

// ---- the source forms ------------------------------------------------------------------

void Model::start_form(FormKind kind, std::int64_t source, std::vector<std::string> values,
                       std::string target)
{
    if (form_.open())
    {
        for (auto &value : values)
            wipe_text(value);
        return; // the open form is finished or left first
    }
    form_.start(kind, source, std::move(values), std::move(target));
    editing_source_id_ = source;
    ask_form();
}

void Model::ask_form()
{
    if (form_.open() && !form_.resuming() && keyboard_ready_)
        want_text(form_.request());
}

void Model::type_form()
{
    if (!form_.resuming())
        return;
    form_.resume();
    ask_form();
}

void Model::fix_form(unsigned step)
{
    if (!form_.resuming())
        return;
    form_.fix(step);
    ask_form();
}

void Model::leave_form()
{
    drop_form_text();
    form_.leave();
    wipe_forms();
    ++revision_; // an Add row says whether it has a draft
}

void Model::cancel_form()
{
    drop_form_text();
    form_.cancel();
    wipe_forms();
    ++revision_; // an Add row says whether it has a draft
}

void Model::wipe_forms()
{
    for (auto *source : {&local_form_, &http_form_})
    {
        wipe_text(source->password);
        wipe_text(source->extra_headers);
    }
}

void Model::drop_form_text()
{
    if (text_wanted_ && FormFlow::form_field(text_wanted_->field))
        text_wanted_.reset();
    if (text_open_ != 0 && FormFlow::form_field(text_field_))
        text_open_ = 0;
}

bool Model::type_form(std::string text)
{
    if (!form_.open() || FormFlow::password(form_.field()))
    {
        wipe_text(text);
        return false;
    }
    drop_form_text();
    form_.resume();
    answer_form(text);
    wipe_text(text);
    return true;
}

void Model::give_up_text()
{
    if (text_open_ != 0 && text_field_ == TextField::parent_pin)
        clear_pin();
    text_wanted_.reset();
    text_open_ = 0;
    if (form_.open())
        leave_form();
}

namespace
{
// Why an address was refused: what to fix.
NoticeCode address_reason(std::string_view text)
{
    const auto starts = [&](std::string_view scheme)
    {
        return text.size() >= scheme.size() &&
               std::equal(scheme.begin(), scheme.end(), text.begin(), [](char a, char b)
                          { return a == std::tolower(static_cast<unsigned char>(b)); });
    };
    return starts("http://") || starts("https://") ? NoticeCode::field_bad_address
                                                   : NoticeCode::field_needs_scheme;
}

// Wipes a copy that may hold a secret when it goes.
struct Wiped
{
    std::string text;
    ~Wiped()
    {
        wipe_text(text);
    }
};
} // namespace

void Model::answer_form(const std::string &text)
{
    editing_source_id_ = form_.source();
    Wiped value{text};
    // A refused answer is asked again, the typed text kept and the reason said.
    const auto refuse = [&](NoticeCode why)
    {
        form_.refuse(text, why);
        ask_form();
    };
    switch (form_.field())
    {
    case TextField::source_url:
        if (refresh_running())
            return refuse(NoticeCode::field_wait_update);
        if (!usb_playlist_path(text) && !iptv::http::IsSupportedPlaylistUrl(text.c_str()))
            return refuse(address_reason(text));
        break;
    case TextField::xtream_server:
    case TextField::server_address:
        if (!iptv::NormalizeXtreamServerUrl(text, &value.text))
            return refuse(address_reason(text));
        break;
    case TextField::xtream_user:
        if (!valid_credential(text.c_str()))
            return refuse(NoticeCode::field_needs_user);
        break;
    case TextField::xtream_password:
    {
        iptv::XtreamCredentials account{form_.value(0), form_.value(1), text};
        const bool valid = iptv::ValidateXtreamCredentials(account);
        wipe_text(account.password);
        if (!valid_credential(text.c_str()))
            return refuse(NoticeCode::field_needs_password);
        if (!valid)
            return refuse(NoticeCode::field_check_account);
        break;
    }
    case TextField::portal_url:
        if (!portal_endpoint(text, &value.text))
            return refuse(address_reason(text));
        break;
    case TextField::portal_mac:
        if (!portal_mac(text, &value.text))
            return refuse(NoticeCode::field_bad_mac);
        break;
    case TextField::tv_address:
        if (!local_tv_address(text, &value.text))
            return refuse(address_reason(text));
        break;
    case TextField::http_header:
        if (!text.empty())
        {
            (void)save_http_header(text); // a refused header is said on the step
            ask_form();
            return;
        }
        value.text = form_.value(form_.step());
        break;
    default:
        break;
    }
    // A Tvheadend with no user name has no password to ask.
    const bool last = form_.field() == TextField::tv_user && text.empty();
    if (!last && form_.next(value.text))
    {
        ask_form();
        return;
    }
    if (last)
        form_.set(value.text);
    saving_form_ = true;
    save_refused_.reset();
    const bool saved = save_form();
    saving_form_ = false;
    drop_form_text(); // a form the save asked for again, as it ends
    if (saved)
    {
        if (form_.kind() == FormKind::server_address)
            form_saved_ = form_.source();
        form_.finish();
        wipe_forms();
    }
    else if (const auto why = std::exchange(save_refused_, std::nullopt))
    {
        // Said on the step it is about: the address, or the last step for the rest.
        const bool address = *why != NoticeCode::field_not_saved && form_.kind() != FormKind::http;
        form_.refuse_at(address ? 0 : form_.step(), *why);
        ask_form();
    }
    else
        leave_form();
}

// ---- the download ---------------------------------------------------------------------

void Model::refresh(bool asked)
{
    refresh_asked_ = refresh_asked_ || asked;
    stop_probe();
    cancel_source_check(ModelStatus::check_stopped_refresh);
    cancel_home_play();
    stop_search_lists();
    vod_.stop();
    stop_guide();
    next_schedule_check_ = platform::unix_time() + 3600;
    diag::event("channel list update asked: source=%d set up=%d already running=%d",
                static_cast<int>(active_source_), is_set_up(active_source_) ? 1 : 0,
                refresh_running() ? 1 : 0);
    if (refresh_running())
    {
        refresh_again_ = true;
        return;
    }
    refresh_again_ = false;
    const bool replacing = refresh_job_ != nullptr; // one queued: its text is "Downloading"
    put_away(std::exchange(refresh_job_, {})); // queued: asked for afresh, with what is chosen now
    if (!is_set_up(active_source_))
    {
        refresh_asked_ = false;
        if (active_source_ == iptv::SourceKind::Xtream ||
            active_source_ == iptv::SourceKind::Portal)
            edit_source(active_source_, false);
        return;
    }

    refresh_before_ = health_[static_cast<unsigned>(active_source_)];
    health_[static_cast<unsigned>(active_source_)] = SourceHealth::refreshing;
    set_status(ModelStatus::updating, Level::busy);
    if (!replacing) // a second ask while one is queued keeps the shown list's words
    {
        title_before_ = source_title_;
        detail_before_ = source_detail_;
    }
    say_downloading();
    channels_cancelled_ = false;
    source_empty_ = false;
    ++refresh_serial_;
    catalog_failed_ = false;
    catalog_error_ = {};
    refresh_wait_told_ = false;
    // Model::admit starts it once every worker let go has left the network and its memory.
    refresh_job_ = std::make_shared<RefreshJob>(this, selected_source_id_);
    jobs_.submit(refresh_job_, {paths().catalog});
    jobs_.admit_now(refresh_job_); // as start_refresh did: at once when nothing is in the way
}
void Model::say_downloading()
{
    set_source_text(say(ModelStatus::downloading_source, {}, {source_name(active_source_)}),
                    say(catalog_loaded_ ? ModelStatus::saved_meanwhile : ModelStatus::first_time));
}
// For a source left or removed before its update began.
void Model::drop_queued_refresh()
{
    if (!refresh_job_ || !refresh_job_->queued())
        return;
    put_away(std::exchange(refresh_job_, {}));
    refresh_asked_ = false;
    health_[static_cast<unsigned>(active_source_)] =
        refresh_before_ == SourceHealth::refreshing ? SourceHealth::saved : refresh_before_;
    ++revision_;
}
bool Model::refresh_waiting() const
{
    return (refresh_job_ && refresh_job_->queued()) || refresh_again_;
}
// As the download is admitted: what it needs, copied.
void Model::prepare_refresh(RefreshJob &job)
{
    if (refresh_wait_told_)
        say_downloading();
    refresh_wait_told_ = false;
    const bool custom = active_source_ == iptv::SourceKind::Custom;
    const bool account = active_source_ == iptv::SourceKind::Xtream;
    job.kind = active_source_;
    job.saved_source_id = selected_source_id_;
    job.http =
        saved_source(selected_source_id_) ? *saved_source(selected_source_id_) : SavedSource{};
    job.url = custom ? custom_url_ : std::string();
    job.cache_path = paths().catalog;
    job.source_id = source_id(active_source_);
    job.account = account ? xtream_ : iptv::XtreamCredentials{};
    job.portal = active_source_ == iptv::SourceKind::Portal ? portal_ : PortalCredentials{};
    job.local = local_source_;
    job.usb_root = usb_root_;
    job.routes = &routes_;
    job.gate = &cache_gate_;
}
std::optional<std::uint64_t> Model::WaitSince::track(bool waiting, std::uint64_t job)
{
    if (!waiting || job != key)
        since.reset();
    key = job;
    if (!waiting)
        return since;
    if (!since)
        since = platform::monotonic_us() / 1000u;
    return since;
}
void Model::cancel_refresh()
{
    if (!refresh_job_)
        return;
    refresh_again_ = false;
    if (refresh_job_->ended())
    {
        consume_refresh(); // it finished first: it wins
        return;
    }
    const std::int64_t source = refresh_job_->source();
    put_away(stop_refresh());
    refresh_requeue_ = false;
    health_[static_cast<unsigned>(active_source_)] =
        refresh_before_ == SourceHealth::refreshing ? SourceHealth::saved : refresh_before_;
    if (!catalog_loaded_)
    {
        row_state_source_ = source;
        row_state_ = {SourceRowState::Kind::not_refreshed, 0};
        catalog_failed_ = true;
        catalog_error_ = {};
        channels_cancelled_ = true;
        set_source_text(say(ModelStatus::not_refreshed), {});
    }
    else
    {
        // The shown list's own words; "a newer copy is on its way" no longer holds.
        set_source_text(title_before_, detail_before_.code == ModelStatus::copy_stale
                                           ? StatusLine<ModelStatus>{}
                                           : detail_before_);
    }
    set_status(ModelStatus::none, Level::ready);
    diag::event("channel list update canceled: source=%lld", static_cast<long long>(source));
    ++revision_;
}
// Its save, if it began, ends early and leaves the old file.
std::shared_ptr<Model::RefreshJob> Model::stop_refresh()
{
    refresh_asked_ = false;
    if (!refresh_job_)
        return {};
    jobs_.interrupt_one(refresh_job_);
    jobs_.cancel(refresh_job_);
    return std::exchange(refresh_job_, {});
}
void Model::put_away(std::shared_ptr<jobs::Job> job)
{
    if (!job)
        return;
    jobs_.cancel(job); // ended: release_results() on the free worker; queued: ended unrun
    jobs_.dispose(std::move(job));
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
    return probe_held(refresh_waiting() || home_waiting_ || vod_.requested() ||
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
        job.error = saved::kSignInRefused;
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

// Runs on the job's thread. It touches its own members, the routes and the file turns;
// the frame loop reads the answer once the job has ended.
//
// The list is read as it arrives: each piece of the download goes to a parser
// that puts its channels into the catalog and keeps nothing else, so a
// list of a hundred megabytes costs the memory of its channels and no more.
// The index of the new catalog is built here too, before the frame loop is
// told: taking the catalog over is then a matter of a few moves.
void Model::RefreshJob::run()
{
    const bool usb = kind == iptv::SourceKind::Custom && usb_playlist_path(url);
    network = usb ? iptv::http::Status::ok : platform::network_init();

    iptv::http::RequestHeaders headers{http.user_agent.c_str(), http.referrer.c_str()};
    headers.extra_headers = http.extra_headers.c_str();
    headers.credential_origin = http.url.c_str();
    // Let go, or the save ended by close().
    const auto stopping = [this]() { return cancelled() || interrupted(); };
    if (network == iptv::http::Status::ok && !stopping())
    {
        const Resource held(*this);
        const auto &control = request();
        if (kind == iptv::SourceKind::HDHomeRun || kind == iptv::SourceKind::Tvheadend)
        {
            fetched = load_local_tv(local, &catalog, &report, &control, source_id);
            count.store(static_cast<unsigned>(catalog.size()), std::memory_order_relaxed);
        }
        else if (kind == iptv::SourceKind::Portal)
        {
            PortalClient client(portal, &control);
            const bool ok = client.load(&catalog, &report, &count, source_id);
            fetched.status = ok ? iptv::http::Status::ok : iptv::http::Status::request_failed;
            account_message = client.error();
        }
        else if (kind == iptv::SourceKind::Xtream)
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
                if (!iptv::BuildXtreamApiUrl(account, action, &endpoint))
                {
                    account_status = iptv::XtreamStatus::invalid_argument;
                    return false;
                }
                // The sign-in (a few hundred bytes) shows whether the server sends gzip.
                fetched = fetch_via_hosts(routes, saved_source_id, endpoint, response.data(),
                                          response.size(), response.max_bytes, &control, &headers,
                                          action.empty() ? AskGzip::sign_in : AskGzip::never);
                return fetched.status == iptv::http::Status::ok && !stopping();
            };
            account_stage = "authentication";
            if (fetch(""))
            {
                account_status =
                    iptv::ParseXtreamAuth(std::string_view(response.data(), fetched.bytes), &auth);
                if (auth.authenticated && (account_status == iptv::XtreamStatus::ok ||
                                           account_status == iptv::XtreamStatus::account_inactive))
                    account_info = {auth.expires_unix, auth.max_connections,
                                    static_cast<std::int64_t>(platform::unix_time())};
                if (account_status != iptv::XtreamStatus::ok)
                    account_message = auth.message;
                server_hint = auth.server_hint;
            }
            else
            {
                reachable = false;
            }
            if (reachable && account_status == iptv::XtreamStatus::ok)
            {
                account_stage = "categories";
                if (fetch("get_live_categories"))
                    account_status = iptv::ParseXtreamCategories(
                        std::string_view(response.data(), fetched.bytes), &categories);
                else
                    reachable = false;
            }
            response = {};
            if (reachable && account_status == iptv::XtreamStatus::ok)
            {
                account_stage = "live-streams";
                if (!iptv::BuildXtreamApiUrl(account, "get_live_streams", &endpoint))
                {
                    account_status = iptv::XtreamStatus::invalid_argument;
                }
                else
                {
                    iptv::XtreamStreamsParser parser(account, categories, source_id, &catalog,
                                                     &report);
                    struct Receiver
                    {
                        RefreshJob *job;
                        iptv::XtreamStreamsParser *parser;
                    } receiver{this, &parser};
                    const iptv::http::ListSink sink{
                        [](void *context, const char *data, std::size_t bytes)
                        {
                            auto *to = static_cast<Receiver *>(context);
                            const bool read = to->parser->Feed(std::string_view(data, bytes));
                            to->job->count.store(static_cast<unsigned>(to->job->catalog.size()),
                                                 std::memory_order_relaxed);
                            // Enough once the catalog is full.
                            return read && !to->parser->full();
                        },
                        &receiver};
                    fetched = fetch_list_via_hosts(routes, saved_source_id, endpoint, sink,
                                                   iptv::kMaxXtreamResponseBytes, &control,
                                                   &headers, AskGzip::if_shown);
                    // Stopped by the parser: what it says is the answer.
                    if (fetched.status == iptv::http::Status::stopped)
                        fetched.status = iptv::http::Status::ok;
                    if (fetched.status == iptv::http::Status::ok && !stopping())
                        account_status = parser.Finish();
                    else
                        catalog.Clear();
                }
            }
        }
        else
        {
            iptv::M3uParser parser(&catalog, source_id, {}, &report);
            struct Receiver
            {
                RefreshJob *job;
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
                    const std::size_t channels = to->job->catalog.size();
                    to->job->count.store(static_cast<unsigned>(channels),
                                         std::memory_order_relaxed);
                    // Enough once the catalog is full, or when this is no playlist.
                    return !to->parser->full() &&
                           (channels != 0 || to->bytes < kPlaylistProbeBytes);
                },
                &receiver};
            fetched = usb ? read_usb_playlist(url, sink, &control, usb_root)
                          : platform::fetch_list(url.c_str(), sink, iptv::http::kMaxListBytes,
                                                 &control, &headers);
            if (fetched.status == iptv::http::Status::stopped)
                fetched.status = report.input_too_large ? iptv::http::Status::response_too_large
                                                        : iptv::http::Status::ok;
            if (fetched.status == iptv::http::Status::ok && !stopping())
                parser.Finish();
            else
                catalog.Clear();
        }
        (void)checkpoint(jobs::point::parse);
        if (!catalog.empty() && !stopping() && begin_save())
        {
            (void)checkpoint(jobs::point::save_begin);
            const CacheTurn turn(gate, cache_path, stopping);
            iptv::StoreReport store_report;
            saved = turn && iptv::SaveCatalog(cache_path, catalog, {.control = &store()},
                                              &store_report) == iptv::StoreStatus::ok;
            diag::log("[save] channel list: %s; %zu titles; rows %u ms, commit %u ms, check %u "
                      "ms, swap %u ms",
                      saved        ? "done"
                      : stopping() ? "ended early"
                                   : "failed",
                      catalog.size(), store_report.rows_ms, store_report.commit_ms,
                      store_report.check_ms, store_report.swap_ms);
            index.build(catalog);
        }
    }
    if (!usb && network == iptv::http::Status::ok)
        platform::network_shutdown();
}

// The account's last answer, without the account: for looking into a provider
// that will not sign in.
void Model::save_account_receipt(const RefreshJob &job) const
{
    const std::string target = path("prosperotv-xtream-receipt.txt");
    const std::string temporary = target + ".tmp";
    const jobs::DiskScope disk(jobs::Disk::small, "save_account_receipt");
    std::FILE *file = std::fopen(temporary.c_str(), "wb");
    if (file == nullptr)
        return;
    std::fprintf(file,
                 "PROSPEROTV_XTREAM_RECEIPT_V1\n"
                 "stage=%s\nnetwork_status=%u\nfetch_status=%u\nhttp_status=%d\n"
                 "native_error=0x%08x\nresponse_bytes=%llu\nxtream_status=%u\n"
                 "xtream_description=%s\nlines_seen=%u\naccepted=%u\nskipped=%u\nchannels=%llu\n",
                 job.account_stage.empty() ? "none" : job.account_stage.c_str(),
                 static_cast<unsigned>(job.network), static_cast<unsigned>(job.fetched.status),
                 job.fetched.http_status, static_cast<unsigned>(job.fetched.native_error),
                 static_cast<unsigned long long>(job.fetched.bytes),
                 static_cast<unsigned>(job.account_status),
                 iptv::XtreamStatusDescription(job.account_status),
                 static_cast<unsigned>(job.report.lines_seen),
                 static_cast<unsigned>(job.report.accepted),
                 static_cast<unsigned>(job.report.skipped),
                 static_cast<unsigned long long>(job.catalog.size()));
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
    if (!refresh_job_ || !refresh_job_->ended())
        return;
    auto held = std::exchange(refresh_job_, {});
    auto &job = *held;
    const bool asked = std::exchange(refresh_asked_, false);
    if (!job.ran())
    {
        ++refresh_finished_;
        refresh_failed_ = true;
        refresh_offline_ = false;
        refresh_again_ = false; // asked while it failed to start: the text below asks again
        row_state_source_ = job.saved_source_id;
        row_state_ = {SourceRowState::Kind::refresh, catalog_loaded_ ? saved_unix_ : 0};
        health_[static_cast<unsigned>(active_source_)] =
            refresh_before_ == SourceHealth::refreshing ? SourceHealth::error : refresh_before_;
        set_status(ModelStatus::update_failed, Level::error);
        set_source_text(say(ModelStatus::update_not_started), say(ModelStatus::try_again));
        if (!catalog_loaded_)
        {
            health_[static_cast<unsigned>(active_source_)] = SourceHealth::error;
            catalog_failed_ = true;
            catalog_error_ = say(ModelStatus::update_not_started_retry);
        }
        else
        {
            notify(Level::warning, NoticeCode::update_not_started);
        }
        put_away(std::move(held));
        return;
    }

    const bool account = job.kind == iptv::SourceKind::Xtream;
    if (account)
        save_account_receipt(job);
    const auto *refreshed = saved_source(job.saved_source_id);
    const bool account_info_ready = account && job.account_info.checked_unix && refreshed &&
                                    refreshed->kind == 2 && refreshed->fingerprint == job.source_id;
    if (account && !job.server_hint.empty() && refreshed)
        server_hints_[job.saved_source_id] = std::move(job.server_hint);
    if (account_info_ready)
    {
        const bool saved = library_.save_account_info(job.saved_source_id, job.account_info);
        if (saved)
            reload_sources();
        else
            for (auto &source : sources_)
                if (source.id == job.saved_source_id)
                    source.account = job.account_info;
        ++revision_;
    }
    const bool success = job.network == iptv::http::Status::ok &&
                         job.fetched.status == iptv::http::Status::ok &&
                         (!account || job.account_status == iptv::XtreamStatus::ok) &&
                         !job.catalog.empty() && job.index.size() == job.catalog.size();
    const unsigned source = static_cast<unsigned>(job.kind);
    diag::event(
        "channel list update ended: source=%u success=%d network=%d fetch status=%d http=%d "
        "native=0x%08x bytes=%zu account=%d channels=%zu skipped=%zu more than held=%d saved=%d",
        source, success ? 1 : 0, static_cast<int>(job.network),
        static_cast<int>(job.fetched.status), job.fetched.http_status,
        static_cast<unsigned>(job.fetched.native_error), job.fetched.bytes,
        account ? static_cast<int>(job.account_status) : -1, job.catalog.size(),
        static_cast<std::size_t>(job.report.skipped), job.report.catalog_full ? 1 : 0,
        job.saved ? 1 : 0);
    if (success)
    {
        catalog_ = std::move(job.catalog);
        saved_after_close_.clear(); // newer than a list saved as the menu closed
        index_ = std::move(job.index);
        catalog_loaded_ = true;
        playlist_cache_needs_refresh_ = false;
        catalog_failed_ = false;
        catalog_error_ = {};
        saved_unix_ = job.saved ? platform::unix_time() : 0;
        {
            // Taking in a refresh, until L4 gives it a loading state.
            const jobs::KnownStall known("refresh adopt reads");
            {
                const jobs::DiskScope disk(jobs::Disk::bulk, "LoadPlaybackResults");
                (void)iptv::LoadPlaybackResults(path("prosperotv-playback-history.sqlite3"),
                                                catalog_.source_id, &catalog_);
            }
            load_source_checks("refresh adopt reads");
        }
        adopt_catalog(false);
        next_guide_check_ = 0;
        if (has_failure_)
            failure_.can_retry = catalog_.Find(failure_.channel_id) != iptv::Catalog::npos;
        health_[source] = job.saved ? SourceHealth::ready : SourceHealth::stale;
        const std::string count = std::to_string(counts_.channels);
        set_status(job.saved ? ModelStatus::up_to_date : ModelStatus::not_saved,
                   job.saved ? Level::ready : Level::warning);
        set_source_text(
            say(job.saved ? ModelStatus::up_to_date : ModelStatus::downloaded_not_saved),
            job.saved ? say(ModelStatus::detail_saved, {count}, {source_name(job.kind)})
                      : say(ModelStatus::detail_not_saved, {count}));
        // Not saved, it is no confirmation: the row says so, and Messages takes it as a note.
        notify(job.saved ? Level::ready : Level::warning, NoticeCode::list_updated, {},
               {say(ModelStatus::channel_count, {count})});
        notices_.back().own = asked;
        notices_.back().source = job.saved_source_id;
        refresh_offline_ = false;
        ++refresh_finished_;
        refresh_failed_ = false;
        row_state_source_ = job.saved_source_id;
        row_state_ = {job.saved ? SourceRowState::Kind::none : SourceRowState::Kind::not_saved, 0};
        if (job.report.catalog_full)
            notify(Level::warning, NoticeCode::too_many_channels, {},
                   {say(ModelStatus::showing_first, {std::to_string(channel_count())})});
    }
    else
    {
        ++refresh_finished_;
        refresh_failed_ = true;
        refresh_offline_ = job.network != iptv::http::Status::ok;
        const bool portal_refused =
            job.kind == iptv::SourceKind::Portal && !job.account_message.empty();
        const Line coded = portal_refused
                               ? say(ModelStatus::verbatim, {job.account_message})
                               : fetch_problem(job.network, job.fetched, account,
                                               job.account_status, job.account_message,
                                               job.report.skipped);
        diag::event("channel list update problem: code=%d detail=%s", static_cast<int>(coded.code),
                    coded.code == ModelStatus::verbatim || coded.args.empty() ? "-"
                                                                              : coded.args[0].c_str());
        const Line problem = without_code(coded);
        const bool empty = job.network == iptv::http::Status::ok &&
                           job.fetched.status == iptv::http::Status::ok &&
                           (!account || job.account_status == iptv::XtreamStatus::ok) &&
                           job.catalog.empty() && job.report.skipped == 0 &&
                           (job.kind != iptv::SourceKind::Custom || job.report.header_seen);
        const bool sign_in = !refresh_offline_ &&
                             (portal_refused ||
                              (account && job.account_status != iptv::XtreamStatus::ok));
        row_state_source_ = job.saved_source_id;
        row_state_ = {sign_in ? SourceRowState::Kind::sign_in : SourceRowState::Kind::refresh,
                      catalog_loaded_ ? saved_unix_ : 0};
        if (catalog_loaded_)
        {
            health_[source] = SourceHealth::stale;
            set_status(ModelStatus::saved_copy, Level::warning);
            set_source_text(say(ModelStatus::update_failed_title),
                            say(ModelStatus::update_failed_detail,
                                {std::to_string(counts_.channels)}, {problem}));
            notify(Level::warning, NoticeCode::list_not_updated, {}, {problem});
        }
        else if (empty)
        {
            // It came, with nothing to play: the source has none, which is no failure.
            refresh_failed_ = false;
            refresh_offline_ = false;
            row_state_ = {SourceRowState::Kind::no_channels, 0};
            health_[source] = SourceHealth::saved;
            set_status(ModelStatus::no_channels, Level::warning);
            set_source_text(say(ModelStatus::no_channels), problem);
            catalog_failed_ = true;
            catalog_error_ = problem;
            source_empty_ = true;
        }
        else
        {
            health_[source] = SourceHealth::error;
            set_status(ModelStatus::no_channels, Level::error);
            set_source_text(say(ModelStatus::list_not_downloaded), problem);
            catalog_failed_ = true;
            catalog_error_ = problem;
        }
    }
    if (account_info_ready)
        warn_account_expiry();
    const auto refreshed_kind = job.kind;
    put_away(std::move(held)); // a failed answer's partial list is freed there
    if (success && account)
        refetch_on_demand(refreshed_kind);
    if (refresh_again_)
    {
        refresh_again_ = false;
        refresh();
    }
}

std::vector<Model::SearchResult> Model::local_search_results(std::string_view query,
                                                             bool *truncated) const
{
    std::vector<SearchResult> rows;
    if (truncated)
        *truncated = false;
    if (query.empty())
        return rows;
    constexpr unsigned limit = kSearchLimit;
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
        for (const auto &programme : guide().programmes(item.id))
        {
            if (!contains_nocase(programme.title, query))
                continue;
            append({SearchResult::Kind::programme, std::string(item.id), programme.title,
                    std::string(item.name), programme.start, source},
                   count);
            if (count > limit)
                break;
        }
        if (count > limit)
            break;
    }
    if (searching_)
        if (const auto *active = saved_source(selected_source_id_))
            for (auto &row : rows)
            {
                row.saved_source_id = selected_source_id_;
                row.source_name = active->name;
                row.source_kind = active->kind;
            }
    return rows;
}

std::vector<Model::SearchResult> Model::discovery_results(std::string_view query, std::size_t from,
                                                          std::size_t *next, bool *truncated) const
{
    std::vector<SearchResult> rows;
    const bool current = searching_ && query == discovery_query_ && !query.empty();
    if (next)
        *next = current ? discovery_matches_.size() : 0;
    if (truncated)
        *truncated = current && discovery_truncated_;
    if (!current)
        return rows;
    // Read each provider's current rules once for this result refresh.
    std::map<std::uint64_t, DiscoverySource> policies;
    for (std::size_t i = from; i < discovery_matches_.size(); ++i)
    {
        const auto &match = discovery_matches_[i];
        auto [policy, inserted] = policies.try_emplace(match.result.source_id);
        if (inserted)
            policy->second = discovery_policy(match.result.source_id);
        if (discovery_allowed(match, &policy->second) &&
            (match.result.kind != SearchResult::Kind::channel ||
             ((quality_ == kQualityAny || quality_ == quality_of(match.item)) &&
              matches_channel_filters(match.item, country_, category_, language_))))
            rows.push_back(match.result);
    }
    return rows;
}

std::vector<Model::SearchResult> Model::search_results(std::string_view query,
                                                       bool *truncated) const
{
    auto rows = local_search_results(query, truncated);
    if (!searching_)
        return rows;
    bool cut = false;
    auto more = discovery_results(query, 0, nullptr, &cut);
    std::move(more.begin(), more.end(), std::back_inserter(rows));
    if (truncated)
        *truncated |= cut;
    unsigned counts[4]{};
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&](const SearchResult &row)
                              {
                                  if (++counts[static_cast<unsigned>(row.kind)] <= kSearchLimit)
                                      return false;
                                  if (truncated)
                                      *truncated = true;
                                  return true;
                              }),
               rows.end());
    return rows;
}

} // namespace ptv
