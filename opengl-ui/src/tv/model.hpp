// ProsperoTV - The app without its screens: sources, catalog, filters, favorites.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Everything the interface shows comes from here and everything it does goes
// through here. Nothing in this file draws, and nothing in it knows which
// renderer is in use, so it runs unchanged in tests and on a PC.

#pragma once
#include "tv/share_bundle.hpp"

#include "iptv_catalog.h"
#include "iptv_http.h"
#include "iptv_source_state.h"
#include "iptv_user_state.h"
#include "iptv_xtream.h"
#include "tv/catalog_index.hpp"
#include "tv/channel_text.hpp"
#include "tv/library.hpp"
#include "tv/guide.hpp"
#include "tv/recording.hpp"
#include "tv/source_check.hpp"
#include "tv/source_open.hpp"
#include "tv/portal.hpp"
#include "tv/play_request.hpp"
#include "tv/vod.hpp"
#include "tv/parental.hpp"
#include "tv/sleep_timer.hpp"
#include "tv/status_codes.hpp"

#include <array>
#include <deque>
#include <atomic>
#include <mutex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{

// Read-only playback view. The owner must detach the remote handler before
// changing or destroying the borrowed catalogue and guide.
struct RemoteBrowseView
{
    const iptv::Catalog *catalog = nullptr;
    const Guide *guide = nullptr; // valid for the frame it was made in only
    std::vector<unsigned> order;
    std::vector<std::uint8_t> marks;
    // Borrowed only for a synchronous menu request; playback owns its copies.
    std::span<const unsigned> menu_order;
    std::span<const std::uint8_t> menu_marks;
    const std::map<std::string, std::string, std::less<>> *menu_names = nullptr;
    bool parental_prompt = false;
    std::map<std::string, std::string, std::less<>> names;
    std::string source, current_channel, selected;
    int handle(std::string_view input, std::string &output);
    std::string selection_request() const;
};

// The lists a catalog is browsed by.
enum class Group : std::uint8_t
{
    all,
    favorites,
    recent,
    news,
    sports,
    kids,
    recently_added,
    most_watched,
    count,
};
inline constexpr unsigned kGroupCount = static_cast<unsigned>(Group::count);

enum class SourceHealth : std::uint8_t
{
    empty,      // not set up
    saved,      // set up, nothing downloaded yet
    cached,     // showing the copy saved on the console
    refreshing, // downloading now
    ready,      // downloaded and saved
    stale,      // the last download failed or could not be saved
    error,      // nothing to show
};

// Something that happened and is worth a line on screen once.
struct Notice
{
    Level level = Level::ready;
    NoticeCode code = NoticeCode::text;
    std::vector<std::string> args; // put into the code's wording
    std::string title;             // NoticeCode::text: said as they are
    std::string body;
    float seconds = 0.0f; // how long it stays; 0: as long as notices usually do
    std::vector<StatusLine<ModelStatus>> lines{}; // put into the code's wording
};

// The last channel that would not open.
struct PlaybackFailure
{
    std::string channel_id;
    std::string channel_name;
    std::string reason;
    unsigned attempts = 0;
    bool can_retry = false; // the channel is still in the catalog
};

// What the interface keeps across a channel: the menu is closed while video
// plays and reopened where it was.
struct ViewState
{
    static constexpr int on_demand_tab = 2; // App's On Demand tab
    int tab = 0;
    Group live_group = Group::all;
    std::string focused_channel; // its id
    int focused_source = 0;
    int vod_kind = -1, vod_focus = 0;
    bool vod_all = false;
    std::string vod_genre, vod_year;
    int vod_sort = 0;
    std::string vod_category, vod_series, vod_series_name, vod_series_cover, vod_query;
    std::string vod_series_group;
    bool vod_series_adult = false;
};

// Every file saved for one source, named as today's builds name them. A row's kind is fixed, so
// rows 1-3 are named by kind and the rest by row.
struct SourcePaths
{
    static SourcePaths of(const std::string &cache_dir, std::int64_t row, iptv::SourceKind kind);
    std::string catalog, guide, checks;
    std::string vod(VodKind kind, std::string_view series) const;
    // Starts every name saved beside the catalog, and no other source's.
    std::string prefix() const;
};

class Model final : private jobs::Policy
{
  public:
    static constexpr unsigned kFacetMax = CatalogIndex::kFacetMax;

    // data_dir is where the app keeps its files: the title's own storage or
    // /data/prosperotv/config on the console, any folder on a PC. cache_dir
    // holds the downloaded channel lists; empty means beside the rest.
    explicit Model(std::string data_dir, std::string cache_dir = {});
    ~Model();
    Model(const Model &) = delete;
    Model &operator=(const Model &) = delete;
    // Lets every job go and waits until each thread has ended, so each job's NetworkShutdown runs
    // before the static destructors. The scheduler stays closed for good: call it only just before
    // sys::quit(), never to end a menu session (close() does that).
    void shutdown();

    // ---- one menu session ----
    // open() reads the sources, the lists and the saved catalog, and starts a
    // download when the saved copy is old. close() ends the keyboard and lets
    // the downloads go without waiting for them. Both may be called again and
    // again; the filters and the view survive.
    bool open();
    void close();
    // How many times close() was called: what waited for the menu can tell it was left.
    std::uint64_t closes() const
    {
        return closes_;
    }
    // What close() let go, taken in once it has ended: the lists it cut are queued again once.
    // Never waits; true once nothing close() cut is alive. open() and poll() call it too.
    bool settle();
    // Before the player: settles until no job with big results or a decoder is alive, or the heap
    // has kPlayerNeed free, or `budget_ms` has gone by. No menu frame is drawn meanwhile. False
    // when the budget ran out.
    bool settle_for_player(unsigned budget_ms = 3000);
    // After an address failed. again: its decoder would not open before its first picture while
    // one settle_for_player() left open was alive, and that one has ended within 250 ms: the
    // address is tried once more. stuck: still alive, so the attempt ends with a notice and
    // no address is blamed. Otherwise none: the next address.
    enum class DecoderRetry : std::uint8_t
    {
        none,
        again,
        stuck,
    };
    DecoderRetry retry_decoder_open(bool decoder_open_failed);
    static constexpr std::size_t kPlayerNeed = 384u * 1024u * 1024u;
    // A backup or restore: begin_storage() closes and holds every job back; poll_storage(), each
    // frame, is true once no job is alive; then close_for_storage() ends this model's lifetime.
    // Recreate it before browsing again. cancel_storage() instead opens it again, and a recording
    // begin_storage() stopped starts again into a new file. close_for_storage() refuses, logged,
    // before begin_storage() or while a job is alive.
    void begin_storage();
    bool poll_storage();
    void cancel_storage();
    bool close_for_storage();
    bool storage_waiting() const
    {
        return storage_wait_;
    }
    // A removed source's files are still being deleted.
    bool removing_files() const;
    // A list, its results, the guide or a count is being read off the UI thread, another source's
    // channel looked up, the USB drives scanned, check results written, or the channel history is
    // due. Also the frame after a saved guide is taken in, before a download may begin
    // (poll_guide).
    bool reading() const;
    // The drives and top-level playlists under `root` ("" is the namespace root), scanned on a
    // job, one at a time. The number of the scan that will answer; usb_scanned() once it is taken
    // in. One cut short by a close is asked again under the same number.
    std::uint64_t scan_usb(); // usb_root()
    std::uint64_t scan_usb(std::string root);
    bool usb_scanned(std::uint64_t scan) const
    {
        return usb_taken_ >= scan;
    }
    bool usb_scanning() const
    {
        return usb_scan_ != nullptr;
    }
    // What the last scan found, and where.
    const std::string &usb_scanned_root() const
    {
        return usb_scanned_root_;
    }
    const std::vector<std::string> &usb_drives() const
    {
        return usb_drives_;
    }
    const std::vector<std::string> &usb_playlists() const
    {
        return usb_playlists_;
    }
    bool export_shared_library(SharedLibrary &out);
    // Once per frame: keyboard answers, the steps of the account form, and
    // the result of a download.
    void poll();
    void set_hide_failed(bool hide);
    // Attempts startup playback once per application lifetime, after a catalog arrives.
    void resume_last(bool enabled);

    enum class ParentalAction
    {
        set_pin,
        unlock,
        lock,
        kids,
        remove_pin
    };
    void parental_action(ParentalAction action);
    const Parental &parental() const
    {
        return parental_;
    }
    bool pin_prompt() const
    {
        return pin_step_ != PinStep::none;
    }
    bool require_parent();
    // Whether a source can be changed now; says why not (parental controls, an update, a form).
    bool source_change_allowed();
    // The same, and the keyboard is up; says why not.
    bool source_form_allowed();
    bool playback_allowed() const;
    bool viewing_tick(bool active);
    // Installed even without OSD fonts; 2 asks the native player to stop.
    int viewing_control()
    {
        return viewing_tick(true) ? 0 : 2;
    }
    bool set_viewing_limits(unsigned minutes, int bedtime, unsigned wake);

    bool content_allowed(const iptv::ChannelView &channel) const;
    bool vod_allowed(unsigned index) const;
    int category_rule(std::string_view category, bool inherited = true) const;
    bool set_category_rule(std::string_view category, int rule);

    std::span<const Facet> provider_categories() const
    {
        return parental_.unlocked() ? index_.provider_categories : protected_categories_;
    }
    const std::string &provider_category() const
    {
        return provider_category_;
    }
    void set_provider_category(std::string_view category);
    bool category_hidden(std::string_view category) const;
    bool hide_category(std::string_view category, bool hidden);
    std::vector<std::string> folders() const
    {
        return library_.folders();
    }
    const std::string &folder() const
    {
        return folder_;
    }
    void set_folder(std::string_view folder);
    bool create_folder(std::string_view name);
    bool rename_folder(std::string_view name, std::string_view replacement);
    bool remove_folder(std::string_view name);
    bool in_folder(std::string_view folder, std::string_view channel) const;
    bool put_in_folder(std::string_view folder, unsigned index, bool included);

    const std::vector<SavedSource> &saved_sources() const
    {
        return sources_;
    }
    // The source on screen: every action on a channel, a title or the guide is this one's.
    std::int64_t selected_source_id() const
    {
        return selected_source_id_;
    }
    // The source in use as the user chose it: on screen once its list is read.
    std::int64_t chosen_source_id() const
    {
        return opening_ ? opening_->source : selected_source_id_;
    }
    // The source shown and the account of it: what was begun on one is not for another.
    using ShownSource = std::pair<std::int64_t, std::uint64_t>;
    ShownSource shown_source() const
    {
        return {selected_source_id_, source_id(active_source_)};
    }
    // A saved list is being read, to be shown.
    bool opening() const
    {
        return opening_.has_value();
    }
    // It will take the place of what is shown, so nothing is called empty yet. Not so while the
    // list on screen is read again.
    bool list_coming() const
    {
        return opening_ && (opening_->source != selected_source_id_ || !catalog_loaded_);
    }
    const SavedSource *saved_source(std::int64_t id) const;
    // ---- server addresses (Xtream) ----
    // A source's addresses in list order with live health, removed ones included.
    std::vector<SourceHost> source_hosts(std::int64_t id) const;
    // The address requests go to first; empty when the source is not routed.
    std::string active_source_host(std::int64_t id) const
    {
        return routes_.active(id);
    }
    // "Check now": queues a sign-in probe of every enabled address (or the one named).
    bool check_source_hosts(std::int64_t id, std::string_view url = {});
    HostRoutes::CheckProgress source_hosts_check(std::int64_t id) const
    {
        return routes_.check_progress(id);
    }
    // An Off source's addresses get no probe.
    bool source_hosts_resting(std::int64_t id) const
    {
        return routes_.resting(id);
    }
    // The server the provider names in its sign-in reply, when it is none of the source's.
    std::string suggested_host(std::int64_t id) const;
    // Address list edits; `url` names a stored address. They never reload the channel list.
    bool add_source_host(std::int64_t id, std::string_view url);
    bool replace_source_host(std::int64_t id, std::string_view url, std::string_view next);
    bool move_source_host(std::int64_t id, std::string_view url, int step);
    bool set_source_host_enabled(std::int64_t id, std::string_view url, bool enabled);
    bool remove_source_host(std::int64_t id, std::string_view url);
    // The keyboard asks for an address only: a new one when `url` is empty.
    bool prompt_source_host(std::int64_t id, std::string url);
    // After playback: credits `hop_url` when the player moved, else the candidate (1-based).
    void report_playback_host(const PlayRequest &request, unsigned selected,
                              std::string_view hop_url = {});
    // An address check runs, and was not let go.
    bool probe_busy() const;
    // The channel list and guide downloads (below).
    struct RefreshJob;
    struct GuideJob;
    // The background jobs' counts, for tests and the diagnostics.
    jobs::Scheduler::Stats job_stats() const
    {
        return jobs_.stats();
    }
    // The menu's own jobs (preview, images, the portal link, sharing) run here too.
    jobs::Scheduler &jobs()
    {
        return jobs_;
    }
    // A search's own list, for tests.
    VodLibrary &search_library(VodKind kind)
    {
        return kind == VodKind::movies ? search_movies_ : search_shows_;
    }
    // An address or source check let go has not left the network yet: whoever connects next
    // waits.
    bool releasing() const
    {
        const auto view = jobs_.view();
        return view.stopping(jobs::JobClass::address_check) +
                   view.stopping(jobs::JobClass::source_check) >
               0;
    }
    // A source check holds a decoder and a connection: a preview starts once none is alive.
    bool source_check_alive() const
    {
        const auto view = jobs_.view();
        return view.running(jobs::JobClass::source_check) +
                   view.stopping(jobs::JobClass::source_check) >
               0;
    }
    // Turns at the saved lists' files, shared by every worker.
    CacheGate &cache_gate()
    {
        return cache_gate_;
    }
    // Long on-demand lists in memory now, those on their way included.
    unsigned long_lists() const;
    // The saved guide of the source in use.
    std::string guide_path() const;
    // Any download of the Model's own: refresh, probe, on demand, search, guide or check.
    bool network_busy() const
    {
        return refreshing() || probe_busy() || vod_.busy() || search_busy() ||
               home_series_.busy() || guide_refreshing() || check_active_;
    }
    void use_saved_source(std::int64_t id);
    void add_source(iptv::SourceKind kind);
    bool import_usb_playlist(const std::string &path);
    const std::string &usb_root() const
    {
        return usb_root_;
    }
    void set_usb_root(std::string root)
    {
        usb_root_ = std::move(root);
    }
    void edit_saved_source(std::int64_t id);
    bool edit_source_http(std::int64_t id);
    bool set_source_user_agent(std::int64_t id, const std::string &user_agent);
    bool remove_source(std::int64_t id);
    bool set_schedule(std::int64_t id, RefreshSchedule schedule);
    // Order and on/off; defaults (on, by id) when the library has no preferences.
    SourcePrefs source_prefs(std::int64_t id) const;
    // One place among the rows Sources shows; step -1 is up.
    bool move_source(std::int64_t id, int step);
    // The source in use is never turned off.
    bool set_source_enabled(std::int64_t id, bool enabled);
    // Uses a source the user chose, turning it on first when it is Off; false when not in use.
    bool use_turning_on(std::int64_t id);
    // When the list shown for a row was saved: its last good refresh, else the open copy's.
    std::int64_t source_list_unix(std::int64_t id) const;
    // Sources are set up and every one is Off, with none in use: Live TV says so.
    bool all_sources_off() const;
    // Called on the menu thread by the authenticated phone remote.
    int remote_sources(std::string_view input, std::string &output);
    int remote_browse(std::string_view input, std::string &output);
    RemoteBrowseView remote_browse_view(bool snapshot = true) const;
    VodLibrary &vod()
    {
        return vod_;
    }
    const VodLibrary &vod() const
    {
        return vod_;
    }
    struct SearchResult
    {
        enum class Kind
        {
            channel,
            movie,
            show,
            programme
        };
        Kind kind = Kind::channel;
        std::string id, title, detail;
        std::int64_t programme_start = 0;
        std::uint64_t source_id = 0;
        std::int64_t saved_source_id = 0;
        std::string source_name{};
    };
    void begin_search();
    void end_search();
    void set_vod_overview(bool active, bool force = false);
    std::optional<unsigned> vod_count(VodKind kind) const;
    bool searching() const
    {
        return searching_;
    }
    std::vector<SearchResult> search_results(std::string_view query,
                                             bool *truncated = nullptr) const;
    // worded in status_text.cpp; moves to the presenter in L3
    std::string search_status() const;
    // What an empty result list says: never "no matches" while anything is on its way.
    ModelStatus search_empty() const;
    // worded in status_text.cpp; moves to the presenter in L3
    std::string search_empty_text() const;
    unsigned search_revision() const
    {
        return search_movies_.revision() + search_shows_.revision() + discovery_revision_;
    }
    bool activate_search_vod(const SearchResult &result);
    // One of another source is acted on once that source is on screen.
    bool activate_search_result(const SearchResult &result);
    // Anything else the user does meanwhile drops it.
    void drop_search_result()
    {
        after_open_.reset();
    }
    // A show or programme that was activated, for its screen to open.
    std::optional<SearchResult> take_search_navigation()
    {
        return std::exchange(search_navigation_, std::nullopt);
    }
    bool channel_visible(unsigned index) const;
    bool search_loading() const
    {
        return search_busy() || search_pending() || discovering() ||
               (searching_ && !query_.empty() && query_ != discovery_query_);
    }
    // Saved on-demand lists still to fetch again after a live refresh.
    bool refetching_on_demand() const
    {
        return vod_refetching_ >= 0 || !vod_refetch_.empty();
    }
    bool search_vod_allowed(const iptv::ChannelView &item) const;
    struct HomeItem
    {
        std::string id, title, detail, logo;
        bool on_demand = false;
        std::uint64_t position_us = 0, duration_us = 0;
    };
    std::array<std::vector<HomeItem>, 3> home_items() const;
    bool play_home(std::string_view id, bool on_demand);
    bool cancel_home_play();
    bool play_vod(unsigned index);
    struct SeriesResume
    {
        unsigned index = 0; // into vod().catalog()
        std::uint64_t position_us = 0;
    };
    // Where to carry on with the show whose episodes are loaded: the episode
    // watched last, at the position it was left at.
    std::optional<SeriesResume> series_resume() const;
    bool play_series_resume();
    std::optional<VodTrack> vod_track(std::uint64_t source, std::string_view id,
                                      VodTrackKind kind) const
    {
        return library_.vod_track(selected_source_id_, source, id, kind);
    }
    bool save_vod_track(std::uint64_t source, std::string_view id, VodTrackKind kind,
                        const VodTrack &track)
    {
        return library_.save_vod_track(selected_source_id_, source, id, kind, track);
    }
    bool forget_vod_track(std::uint64_t source, std::string_view id, VodTrackKind kind)
    {
        return library_.forget_vod_track(selected_source_id_, source, id, kind);
    }
    bool save_vod_progress(std::string_view id, std::uint64_t position_us,
                           std::uint64_t duration_us);
    bool finish_vod(const PlayRequest &request, std::uint64_t position_us,
                    std::uint64_t duration_us, bool completed);
    bool ask_vod_query();

    // ---- the catalog ----
    bool has_catalog() const
    {
        return catalog_loaded_;
    }
    unsigned channel_count() const
    {
        return static_cast<unsigned>(catalog_.size());
    }
    // What the source holds: its live channels, and its films and shows when known.
    struct CatalogCounts
    {
        unsigned channels = 0;
        std::optional<unsigned> movies, shows;
    };
    const CatalogCounts &counts() const
    {
        return counts_;
    }
    // A channel as the catalog holds it: read it and let it go (the texts are
    // the catalog's own, and a download replaces the catalog).
    iptv::ChannelView channel(unsigned index) const
    {
        auto value = catalog_[index];
        if (const auto name = channel_names_.find(value.id); name != channel_names_.end())
            value.name = name->second;
        return value;
    }
    bool rename_channel(std::string_view id, std::string_view name);
    // A channel and the source it is of, for text typed while another source may take the screen.
    struct ChannelKey
    {
        std::int64_t row = 0;
        std::uint64_t source_id = 0;
        std::string id;
    };
    ChannelKey channel_key(std::string_view id) const
    {
        return {selected_source_id_, source_id(active_source_), std::string(id)};
    }
    // On screen or not; false once its source was removed or is another account's.
    bool rename_channel(const ChannelKey &channel, std::string_view name);
    bool hide_channel(std::string_view id, bool hidden);
    std::vector<unsigned> hidden_channels() const;
    bool move_channel(std::string_view id, int direction);
    bool reset_channel_order();
    // The channels the group, the search and the filters leave, in the order
    // of the alphabet (see sort_key).
    unsigned visible_count() const
    {
        return visible_count_;
    }
    // The catalog index of the channel at a position of that list.
    unsigned visible(unsigned position) const
    {
        return visible_[position];
    }
    // Where a channel is in that list, or -1.
    int position_of(std::string_view channel_id) const;
    std::optional<iptv::ChannelView> find(std::string_view channel_id) const;
    // The letter (0 for '#', 1 to 26) the channel at a position is filed under.
    int letter_at(unsigned position) const;
    // The position of the first channel of that list under a letter, or -1.
    int letter_start(int letter) const
    {
        return visible_count_ > 0 && letter >= 0 && letter < kLetterCount
                   ? letter_starts_[static_cast<unsigned>(letter)]
                   : -1;
    }
    // A channel's place in the whole catalog read in the order of the
    // alphabet, from 1: the number it is known by whatever narrows the list.
    unsigned number_of(unsigned catalog_index) const
    {
        return catalog_index < index_.ranks.size() ? index_.ranks[catalog_index] + 1u : 0u;
    }
    std::string number_label(unsigned catalog_index) const;
    // Only the visible list can be reached. -1 means missing; -2 means ambiguous.
    int position_for_number(std::string_view number) const;
    // The scripts the list's names and groups are written in beyond the
    // European ones: the faces for them are large, and loaded only when asked for.
    bool uses_east_asian() const
    {
        return home_east_asian_ || home_series_.east_asian() || index_.east_asian ||
               vod_.east_asian() || search_movies_.east_asian() || search_shows_.east_asian();
    }
    bool uses_korean() const
    {
        return home_korean_ || home_series_.korean() || index_.korean || vod_.korean() ||
               search_movies_.korean() || search_shows_.korean();
    }
    // Changes whenever the visible list may have changed.
    unsigned revision() const
    {
        return revision_;
    }

    // ---- groups ----
    Group group() const
    {
        return group_;
    }
    void set_group(Group group);
    unsigned group_size(Group group) const
    {
        return group_sizes_[static_cast<unsigned>(group)];
    }
    static const char *group_name(Group group);

    // ---- search and filters ----
    const std::string &query() const
    {
        return query_;
    }
    void set_query(std::string_view query);
    std::span<const Facet> countries() const
    {
        return {index_.countries.data(), index_.country_count};
    }
    std::span<const Facet> categories() const
    {
        return {index_.categories.data(), index_.category_count};
    }
    std::span<const Facet> languages() const
    {
        return {index_.languages.data(), index_.language_count};
    }
    const std::string &country() const
    {
        return country_;
    }
    const std::string &category() const
    {
        return category_;
    }
    const std::string &language() const
    {
        return language_;
    }
    unsigned quality() const
    {
        return quality_;
    }
    void set_country(std::string_view value);
    void set_category(std::string_view value);
    void set_language(std::string_view value);
    void set_quality(unsigned quality);
    // A query or a filter narrows the list.
    bool filtering() const;
    void clear_filters();
    // Opens the console keyboard for the search text.
    bool ask_query();

    // ---- one channel ----
    bool is_favorite(const iptv::ChannelView &channel) const;
    bool is_recent(const iptv::ChannelView &channel) const;
    enum class Starred : std::uint8_t
    {
        added,
        removed,
        failed, // the list could not be saved; nothing changed
    };
    Starred toggle_favorite(unsigned catalog_index);

    // ---- playback ----
    // Queues the channel for the player; the frame loop takes the request,
    // closes the menu and plays it.
    bool play(unsigned catalog_index);
    bool play_channel(std::string_view channel_id);
    // The most recent other channel, including outside the current search, but
    // never a hidden or parent-blocked channel.
    std::optional<unsigned> previous_channel(std::string_view current) const;
    bool play_programme(unsigned catalog_index, const Programme &programme);
    bool schedule_programme(unsigned index, const Programme &programme, bool record);
    void poll_programme_jobs();
    bool programme_on(std::int64_t id) const; // a programme job not yet ended
    void toggle_recording(std::string_view channel);
    void toggle_source_check();
    void cancel_source_check(ModelStatus reason = ModelStatus::check_stopped);
    void block_source_check(bool blocked);
    bool checking_source() const
    {
        return check_active_;
    }
    // worded in status_text.cpp; moves to the presenter in L3
    std::string source_check_status() const;

    void cancel_programme_job(std::int64_t id);
    std::vector<ProgrammeJob> programme_jobs() const
    {
        if (!parental_.valid() || parental_.kids_only() ||
            (parental_.enabled() && !parental_.unlocked()))
            return {};
        return programme_jobs_.list();
    }
    // worded in status_text.cpp; moves to the presenter in L3
    std::string programme_notice() const;
    std::string take_programme_notice();
    bool recording() const
    {
        return recorder_.active();
    }
    // A recording runs from this source: it cannot be turned off.
    bool recording_from(std::int64_t id) const
    {
        return recorder_.active() && recording_source_ == id;
    }
    // The guide in use: while a save-only job writes it, it is shared with that job.
    const Guide &guide() const
    {
        return guide_saving_ ? *guide_saving_ : guide_;
    }
    // A download; a save-only job is not one: guide() has every programme meanwhile.
    bool guide_refreshing() const
    {
        return guide_job_ != nullptr && !guide_job_->let_go() && !guide_job_->unsaved;
    }
    // A save-only job has the guide in use, for tests.
    bool guide_saving() const
    {
        return guide_saving_ != nullptr;
    }
    // worded in status_text.cpp; moves to the presenter in L3
    std::string guide_status() const;
    void refresh_guide();
    std::pair<int, int> guide_timing(std::int64_t source) const
    {
        return library_.guide_timing(source);
    }
    bool set_guide_timing(std::int64_t source, int guide_minutes, int catchup_minutes);
    std::string programme_url(const iptv::ChannelView &channel, const Programme &programme,
                              std::int64_t now) const;
    void edit_guide_url(std::int64_t source);
    void edit_guide_mapping(unsigned channel);
    bool set_guide_url(std::int64_t source, std::string_view url);
    bool set_guide_mapping(std::string_view channel, std::string_view guide_id);
    bool set_guide_mapping(const ChannelKey &channel, std::string_view guide_id);
    std::string guide_url_override(std::int64_t source) const
    {
        return library_.guide_url(source);
    }
    std::string guide_match(std::string_view channel) const;
    bool take_play_request(PlayRequest *request);
    // The focused live channel without changing history or playback health.
    std::optional<PlayRequest> preview_request(std::string_view channel_id) const;
    // Source health checks decode without showing video and do not spend viewing time.
    std::optional<PlayRequest> probe_request(std::string_view channel_id) const;
    // Called when the menu reopens after a channel that would not play.
    void report_watch(std::int64_t source, std::string_view channel_id);
    void report_playback_failure(const char *channel_id, const char *channel_name, int result,
                                 unsigned attempts, const char *detail);
    // worded in status_text.cpp; moves to the presenter in L3
    const PlaybackFailure *failure() const;
    void dismiss_failure();
    bool retry_failure();

    // ---- sources ----
    iptv::SourceKind active_source() const
    {
        return active_source_;
    }
    // By library row: two sources of one kind each have their own.
    SourceHealth health(std::int64_t row) const;
    const std::string &custom_url() const
    {
        return custom_url_;
    }
    bool xtream_ready() const;
    const std::string &xtream_server() const
    {
        return xtream_.server_url;
    }
    bool is_set_up(iptv::SourceKind source) const;
    // Queued, running, or not taken in yet; or asked for the source being opened.
    bool refreshing() const
    {
        return refresh_job_ != nullptr || (opening_ && opening_->refresh);
    }
    // The download itself has begun; until then the source can still be changed.
    bool refresh_running() const
    {
        return refresh_job_ != nullptr && !refresh_job_->queued();
    }
    // How many channels the download in progress has read so far.
    unsigned refresh_progress() const
    {
        return refresh_job_ ? refresh_job_->count.load(std::memory_order_relaxed) : 0u;
    }
    bool keyboard_ready() const
    {
        return keyboard_ready_;
    }
    // Makes a source the one in use. A source that is not set up opens its form.
    void use_source(iptv::SourceKind source);
    // Opens the form of a source (the address, or the three account fields).
    void edit_source(iptv::SourceKind source);
    // Downloads the source in use again.
    void refresh();
    // What Try again and Options ask for: a saved list that could not be read is read again, any
    // other downloaded.
    void retry_list();
    // When the catalog on screen was saved (seconds since 1970; 0: unknown).
    std::uint64_t saved_unix() const
    {
        return saved_unix_;
    }

    // ---- what to say ----
    Level level() const
    {
        return level_;
    }
    // A few words for the corner of the screen.
    // worded in status_text.cpp; moves to the presenter in L3
    std::string status() const;
    // The source in use: a headline and a sentence.
    // worded in status_text.cpp; moves to the presenter in L3
    std::string source_title() const;
    // worded in status_text.cpp; moves to the presenter in L3
    std::string source_detail() const;
    // Nothing to browse and the download failed: why.
    bool catalog_failed() const
    {
        return catalog_failed_;
    }
    // worded in status_text.cpp; moves to the presenter in L3
    std::string catalog_error() const;
    // worded in status_text.cpp; moves to the presenter in L3
    std::vector<Notice> take_notices();
    // Something the app itself has to say (a newer version exists).
    void announce(Level level, std::string title, std::string body, float seconds);

    ViewState view;
    SleepTimer sleep_timer;
    bool check_sleep_timer();

  private:
    void poll_source_check();
    std::uint64_t source_check_identity() const;
    std::uint64_t check_identity(std::int64_t row, std::uint64_t source_id) const;
    // Check results are kept here and written by check_flush jobs, one at a time, each taking
    // every batch queued.
    struct CheckFlushJob;
    struct CheckBatch
    {
        std::uint64_t session = 0; // the check it is of
        bool opening = false;      // the store opened, nothing written: may the check begin?
        std::string path;
        std::uint64_t source = 0;
        std::vector<CheckStore::Row> rows;
    };
    void queue_check_rows(bool opening = false);
    // Takes in the batch that ended and starts the next. Never waits.
    void pump_check_flushes();
    // Teardown, nothing alive: the batches left are written here.
    void write_check_batches();
    std::deque<CheckBatch> check_batches_;
    std::shared_ptr<CheckFlushJob> check_flush_;
    std::vector<CheckStore::Row> check_rows_;
    std::string check_path_;
    std::uint64_t check_flushed_ = 0, check_session_ = 0;
    bool check_opening_ = false;    // the opening batch has not ended
    bool checks_apply_due_ = false; // the saved results are read once a check_flush job ends
    bool check_active_ = false, check_blocked_ = false;
    std::uint64_t check_source_ = 0, check_fingerprint_ = 0, check_next_ = 0;
    std::size_t check_cursor_ = 0, check_total_ = 0, check_passed_ = 0, check_failed_ = 0,
                check_skipped_ = 0;
    std::string check_channel_;
    ModelStatus check_message_ = ModelStatus::check_idle;
    std::vector<unsigned> check_order_;

    enum class PinStep
    {
        none,
        create,
        confirm,
        unlock
    };
    void poll_pin();
    void clear_pin();
    void parental_changed();
    static void on_pin(const char *text, void *self);
    mutable std::mutex viewing_mutex_;
    Parental parental_;
    PinStep pin_step_ = PinStep::none;
    bool pin_pending_ = false;
    std::string first_pin_;
    std::map<std::string, int> category_rules_;
    // The source the category settings were last read for (0: none since start or a profile
    // switch). A failed first read locks every category until a read succeeds (fail closed).
    std::uint64_t category_source_ = 0;
    bool categories_unread_ = false, categories_told_ = false;
    std::uint64_t next_category_read_us_ = 0;
    void read_category_settings();
    std::vector<Facet> protected_categories_;
    enum class AccountStep : std::uint8_t
    {
        none,
        server,
        username,
        password,
        portal_address,
        portal_mac,
        local_address,
        local_username,
        local_password,
        http_user_agent,
        http_referrer,
        http_extra,
    };

    std::string path(const char *name) const;
    SourcePaths paths() const; // the selected source's
    static void remove_cache_files(const SourcePaths &paths);
    std::uint64_t source_id(iptv::SourceKind source) const;
    bool newer_list_saved() const; // than the one shown, as the menu closed
    // `indexed`: the names index_ was built with.
    void adopt_catalog(bool inspect, const ChannelNames &indexed);
    void mark_lists();
    void recount_groups();
    void rebuild_visible();
    void set_status(ModelStatus label, Level level);
    void set_source_text(StatusLine<ModelStatus> title, StatusLine<ModelStatus> detail);
    void notify(Level level, std::string title, std::string body = {});
    void notify(Level level, NoticeCode code, std::vector<std::string> args = {},
                std::vector<StatusLine<ModelStatus>> lines = {});
    void announce(Level level, NoticeCode code, std::vector<std::string> args, float seconds);
    void warn_account_expiry();
    void apply_source_http(PlayRequest &request) const;
    static void on_http_user_agent(const char *text, void *self);
    static void on_http_referrer(const char *text, void *self);
    static void on_http_extra(const char *text, void *self);

    void apply_custom_url(const char *url);
    void apply_account_server(const char *server);
    void apply_account_username(const char *username);
    void apply_account_password(const char *password);
    void continue_account_form();
    void consume_refresh();
    void prepare_refresh(RefreshJob &job);
    // Lets the download go; close() waits for it with the other workers, then asks whether it
    // saved.
    std::shared_ptr<RefreshJob> stop_refresh();
    // A download waits to begin: queued, or asked for again while one runs.
    bool refresh_waiting() const;
    void save_account_receipt(const RefreshJob &job) const;
    void load_library();
    bool save_source_form(std::string_view url, const iptv::XtreamCredentials *account);
    bool commit_source(SavedSource source, bool activate = true);
    static void on_portal_address(const char *text, void *self);
    static void on_portal_mac(const char *text, void *self);
    static void on_local_address(const char *text, void *self);
    static void on_local_username(const char *text, void *self);
    static void on_local_password(const char *text, void *self);
    void commit_local_form();
    void select_source_record(const SavedSource &source);
    void reload_sources();
    void sync_routes();
    // The one writer of an address list: library, routes and the slot-3 file; no reload.
    bool save_hosts(std::int64_t id, const std::vector<SourceHost> &hosts);
    // A source's live addresses then its removed ones, or why not (said).
    bool editable_hosts(std::int64_t id, std::vector<SourceHost> *live,
                        std::vector<SourceHost> *removed);
    static void on_source_host(const char *text, void *self);
    void apply_routes(PlayRequest &request) const;
    void flush_host_health(bool now);
    void poll_probe();
    void stop_probe();
    struct ProbeJob;
    bool reap_probe();
    void finish_probe(ProbeJob &job);
    bool prepare_probe(ProbeJob &job);
    // Something wants the network or the stream more than an address check.
    bool probe_wanted() const;
    // jobs::Policy (model_jobs.cpp).
    jobs::Admit admit(const jobs::Job &job, const jobs::View &view) override;
    bool cancel_running(const jobs::Job &job, const jobs::View &view) override;
    std::uint32_t order(const jobs::Job &job) const override;
    void mark_visibility();
    bool refresh_needed() const;
    std::uint64_t guide_source_id() const;
    void stop_guide();
    void poll_guide();
    bool reap_guide();
    void retire_guide();
    bool prepare_guide(GuideJob &job);
    // Done with a job that ended or never began: what is left of its answer is freed on the
    // free worker, which also has the last of the job when it can.
    void put_away(std::shared_ptr<jobs::Job> job);
    void apply_guide(GuideJob &job);
    void save_guide_again();
    // A save-only job's guide comes back to guide_; false when it was not that job.
    bool take_back_guide(GuideJob &job);
    void end_guide(GuideJob &job, bool let_go);
    void drop_unsaved_guide();
    ModelStatus guide_ready_status(bool saved) const;
    void load_guide();
    // Nobody but `except` has, or is still letting go of, the app's one network turn.
    bool network_free(const VodLibrary *except = nullptr) const;
    // What those let go are still doing, for whoever waits for the network.
    VodWait waiting_for() const;
    void drop_queued_refresh();
    // No other library is reading, downloading or letting go of a list.
    bool lists_idle(const VodLibrary *except = nullptr) const;
    // The library a job is of (its tag), or null.
    const VodLibrary *library_of(const void *tag) const;
    // poll_libraries' turns, now Model::admit's: whose download may go next.
    bool library_turn(const VodLibrary &library) const;
    void say_downloading();
    void say_using_kind();
    void poll_libraries();
    void tell_libraries();
    void leave_search_lists();
    void stop_search_lists();
    // Lets every worker go, without waiting. For closing, storage and deleting only.
    void release_workers();
    void interrupt_files(const std::string &prefix = {});
    bool reap_workers();

    static void on_query(const char *text, void *self);
    static void on_vod_query(const char *text, void *self);
    ShownSource vod_query_source_{}; // the one it was asked on
    void reload_guide_configuration();
    static void on_guide_url(const char *text, void *self);
    static void on_guide_mapping(const char *text, void *self);
    static void on_custom_url(const char *text, void *self);
    static void on_account_server(const char *text, void *self);
    static void on_account_username(const char *text, void *self);
    static void on_account_password(const char *text, void *self);

    std::string data_dir_;
    std::string cache_dir_;
    bool opened_once_ = false;
    bool keyboard_ready_ = false;
    Library library_;
    ProgrammeJobs programme_jobs_;
    std::int64_t recording_job_ = 0;
    std::int64_t recording_source_ = 0; // of recording_job_
    std::uint64_t next_job_check_ = 0;
    std::optional<Notice> programme_notice_;
    std::vector<SavedSource> sources_;
    std::vector<SourcePrefs> prefs_;
    // When each row's saved list was written, for rows with no refresh on record yet.
    ListTimes list_unix_;
    ListFiles list_files() const;
    // The saved-list line for the source in use after a refresh that did not work; none: none.
    std::optional<ModelStatus> last_failure() const;
    std::int64_t selected_source_id_ = 1;
    std::int64_t editing_source_id_ = 2;
    RefreshSchedule schedule_ = RefreshSchedule::daily;
    std::uint64_t next_schedule_check_ = 0;
    std::unordered_set<std::string> hidden_categories_;
    std::unordered_set<std::string> hidden_channels_;
    std::map<std::string, std::string, std::less<>> channel_names_;
    std::vector<std::string> channel_order_, favorite_order_;
    std::unordered_set<std::string> folder_channels_;
    std::string provider_category_;
    std::string folder_;
    bool hide_failed_ = false;
    bool resume_attempted_ = false;
    Guide guide_;
    mutable bool home_east_asian_ = false, home_korean_ = false;
    // Before the libraries and jobs: the workers use these until they are joined.
    HostRoutes routes_;
    CacheGate cache_gate_;
    // Before the libraries: it outlives them, and its jobs end before what they use goes.
    jobs::Scheduler jobs_{this};
    // After the scheduler: their jobs are its, and they let go of them before it ends.
    SourceCheck source_check_{&jobs_};
    Recorder recorder_{&jobs_};
    // close(): what it cut, taken in by settle().
    bool closing_ = false;
    std::uint64_t closes_ = 0;
    std::vector<VodKind> closing_unfinished_;
    std::vector<std::shared_ptr<RefreshJob>> closing_refreshes_;
    bool settle_closing();
    // begin_storage() .. close_for_storage() or cancel_storage().
    bool storage_wait_ = false;
    std::uint64_t storage_logged_us_ = 0;
    bool decoder_left_ = false; // settle_for_player() ran out with a decoder open
    std::int64_t storage_cut_ = 0;       // the programme job begin_storage() stopped
    std::int64_t restart_recording_ = 0; // set pending again once its recorder has ended
    // A removed source's files, deleted off the UI thread.
    struct RemoveFilesJob;
    std::vector<std::shared_ptr<jobs::Job>> removals_;
    VodLibrary vod_;
    VodLibrary home_series_;
    ResumeItem home_playback_;
    std::int64_t home_source_ = 0;
    std::uint64_t home_fingerprint_ = 0;
    bool home_waiting_ = false, home_notified_ = false;
    std::uint64_t home_deadline_ = 0;
    void notify_home_download();
    void clear_home_playback();
    void poll_home_playback();
    bool next_home_episode(const PlayRequest &request);
    VodLibrary search_movies_, search_shows_;
    struct DiscoverySource
    {
        std::int64_t id = 0;
        int kind = 0;
        int guide_shift = 0;
        std::string name;
        std::uint64_t fingerprint = 0, guide_fingerprint = 0;
        SourcePaths paths;
        std::unordered_set<std::string> hidden, hidden_channels;
        std::map<std::string, int> rules;
        std::map<std::string, std::string, std::less<>> names;
        bool valid = false, parental = false, kids = false, unlocked = false;
    };
    struct DiscoveryMatch
    {
        SearchResult result;
        iptv::Channel item;
    };
    void poll_discovery();
    void stop_discovery();
    bool reap_discovery();
    DiscoverySource discovery_policy(std::uint64_t source) const;
    bool discovery_allowed(const DiscoveryMatch &match,
                           const DiscoverySource *policy = nullptr) const;
    // One search of the other sources' files, with copies of all it needs.
    struct DiscoveryJob final : jobs::Job
    {
        DiscoveryJob() : Job(jobs::JobClass::discovery)
        {
        }
        std::vector<DiscoverySource> sources;
        std::string query, country, category, language;
        unsigned quality = 0;
        CacheGate *gate = nullptr;
        // The answer, read once ended.
        std::vector<DiscoveryMatch> matches;
        unsigned missing = 0;
        bool truncated = false;
        void run() override;
        void save(const Guide &written);
        void release_results() override
        {
            matches = {};
        }
    };
    bool discovering() const
    {
        return discovery_job_ != nullptr;
    }
    // Queued or at work; one let go is the scheduler's, and the next one waits for it.
    std::shared_ptr<DiscoveryJob> discovery_job_;
    std::vector<DiscoveryMatch> discovery_matches_;
    std::string discovery_query_, discovery_requested_;
    std::uint64_t discovery_due_ = 0;
    unsigned discovery_revision_ = 0, discovery_missing_ = 0;
    bool discovery_truncated_ = false;
    bool searching_ = false, vod_overview_ = false;
    CatalogCounts counts_;
    // Counted on a job, once the list's file is free.
    void count_saved(VodKind kind);
    // By file: lists whose download playback or closing ended before they were saved.
    InterruptedLists interrupted_saves_;
    std::array<bool, 2> saved_closing_{}; // by kind: saved since close(), until settle()
    static constexpr unsigned kAutomaticTries = 2;
    void requeue_interrupted(std::vector<VodKind> unfinished);
    // Saved on-demand lists to fetch again after a live refresh, one at a time.
    std::vector<VodKind> vod_refetch_;
    int vod_refetching_ = -1; // the kind downloading now, or -1
    void refetch_on_demand(iptv::SourceKind refreshed);
    void poll_refetch();
    void take_saved_lists();
    void refresh_counts(bool inspect = true);
    bool search_busy() const
    {
        return search_movies_.busy() || search_shows_.busy();
    }
    bool search_pending() const
    {
        return (searching_ || vod_overview_) &&
               (search_movies_.requested() || search_shows_.requested());
    }
    bool home_vod_allowed(const ResumeItem &item) const;
    bool queue_home_vod(ResumeItem item);
    bool queue_vod(const iptv::ChannelView &item, const std::string &series,
                   bool inherit_series = true);

  public:
    // One guide download, with copies of all it needs; they are taken as it is admitted.
    // Public, as RefreshJob, for the test of what a job let go keeps.
    struct GuideJob final : jobs::Job
    {
        explicit GuideJob(Model *model) : Job(jobs::JobClass::guide), model(model)
        {
        }
        Model *model;          // admitted() alone
        bool prepared = false; // admitted with an address to fetch
        GuideChannels channels;
        std::vector<std::string> urls;
        std::map<std::string, std::string> mapping;
        std::string file, authorization, origin;
        std::int64_t row = 0;
        SavedSource http;
        std::uint64_t source = 0;
        HostRoutes *routes = nullptr;
        CacheGate *gate = nullptr;
        // The answer, read once ended.
        Guide guide;
        bool ok = false, saved = false, save_failed = false;
        // Save-only: the model's guide, written again after a save cut short. Never changed.
        std::shared_ptr<const Guide> unsaved;
        bool keep = false; // downloaded whole and not saved: taken in even once let go
        bool admitted() override
        {
            return model->prepare_guide(*this);
        }
        void run() override;
        void save(const Guide &written);
        void release_results() override
        {
            if (!keep)
                guide = {};
            channels = {};
        }
    };

  private:
    // Queued, running, or ended and not taken in yet; those let go end on their own.
    std::shared_ptr<GuideJob> guide_job_;
    std::vector<std::shared_ptr<GuideJob>> guide_retired_;
    ModelStatus guide_status_ = ModelStatus::none;
    // A guide let go after its save is read from its file; the status follows that read.
    bool guide_status_due_ = false;
    bool guide_settings_due_ = false;
    void guide_settings_changed(std::int64_t source);
    // A saved guide just taken in is shown, with its status, for a frame before a download begins.
    int guide_read_frames_ = 0;
    // Reads that ended unrun in a row, and when the next is asked for (monotonic us).
    unsigned guide_unrun_ = 0;
    std::uint64_t guide_reread_us_ = 0;
    static constexpr unsigned kGuideRereads = 3;
    // A read taken while a save-only job had the guide: read again once it is given back.
    bool guide_read_after_save_ = false;
    std::uint64_t next_guide_check_ = 0, guide_minute_ = 0;
    // The guide in use is newer than its file: saved again, without a download, when idle.
    bool guide_unsaved_ = false;
    unsigned guide_save_tries_ = 0;
    std::shared_ptr<Guide> guide_saving_; // guide_'s contents while a save-only job runs

    // ---- disk reads off the UI thread; each is taken in once its job has ended ----
    // The saved guide, read once its file is free (guide_load).
    struct GuideLoadJob;
    std::shared_ptr<GuideLoadJob> guide_load_;
    void drop_guide_load();
    void take_guide_load();
    // A saved list's title count, by kind (counts).
    struct CountJob;
    std::array<std::shared_ptr<CountJob>, 2> count_jobs_;
    void drop_count(VodKind kind);
    void take_counts();
    // The live channels last noted in the library and the catalog order last read back, as
    // fingerprints (0: none). An unchanged set is not written again, nor an unchanged order read.
    std::uint64_t observed_set_ = 0, observed_order_ = 0;
    // From this many live channels, one frame says "Saving the channel list…" before the write
    // (55,000 new rows took about 280 ms on the host).
    static constexpr std::uint64_t kSlowObserve = 20000;
    bool observe_due_ = false;
    void observe_history();
    // A due recording's channel in another source's saved list (programme_lookup).
    struct LookupJob;
    std::shared_ptr<LookupJob> lookup_;
    std::map<std::int64_t, unsigned> lookup_unread_; // by programme: files not read just now
    // The USB drives and playlists (usb_scan).
    struct UsbScanJob;
    std::shared_ptr<UsbScanJob> usb_scan_;
    std::vector<std::string> usb_drives_, usb_playlists_;
    std::string usb_scanned_root_;
    std::optional<std::string> usb_next_root_;
    std::uint64_t usb_scan_asked_us_ = 0;
    // One let go after kUsbScanLimitUs, its thread still alive: no other starts until it ends,
    // and each asked meanwhile answers at once with no drive.
    std::shared_ptr<UsbScanJob> usb_slow_;
    // The scan taken in was let go or answered for one: no drive is known (not "none").
    bool usb_timed_out_ = false;
    static constexpr std::uint64_t kUsbScanLimitUs = 10000000u; // then it is let go
    static constexpr std::uint64_t kUsbEarly = 30; // a recording's scan, seconds before it
    static constexpr std::int64_t kUsbLate = 30;   // and asked again until this long after
    void take_usb_answer(UsbScanJob &job, bool timed_out);
    void clear_usb_waits();
    bool usb_slow_alive() const;
    void start_usb_scan(std::string root, std::uint64_t number);
    void answered_usb_scan();
    // Scans asked for and taken in; when the one taken in was asked for (unix time).
    std::uint64_t usb_started_ = 0, usb_taken_ = 0, usb_scanned_unix_ = 0;
    // Waiting for a scan: recordings to schedule, a playlist to import.
    std::uint64_t usb_wait_ = 0;
    std::vector<ProgrammeJob> usb_schedules_;
    std::string usb_import_;
    void take_usb_scan();
    // The source whose saved list is on its way to the screen (source_open). What is shown stays
    // until the whole of it can change at once (take_open).
    struct Opening
    {
        enum class For : std::uint8_t
        {
            menu,   // open()
            choice, // use_saved_source()
            kind,   // use_source() without a library
        };
        std::int64_t source = 0;
        For reason = For::menu;
        bool refresh = false; // asked for meanwhile: once it is shown
        std::shared_ptr<OpenJob> job;
        unsigned tries = 0;         // reads that did not start, were cut short or failed
        std::uint64_t again_us = 0; // read again then; 0: not waiting for that
        bool newer = false;         // reads the list in saved_after_close_
        bool again = false;         // asked for by retry_list()
    };
    std::optional<Opening> opening_;
    bool reread_dropped_ = false; // the shown source's list was being read when another was chosen
    // How often such a read is asked for again.
    static constexpr unsigned kRereads = 3;
    void begin_open(std::int64_t source, Opening::For reason);
    void submit_open(); // for opening_, with copies of what it needs now
    void leave_open();
    void drop_open();
    // While another source opens, the one shown keeps its live list alone: its films, series and
    // search lists are read again if it stays.
    void set_lists_aside();
    void take_lists_back();
    void configure_search_lists(bool reload = false);
    bool update_left_ = false; // an update of the source shown was queued as another was chosen
    void take_open();
    void show_source(std::int64_t source);
    void show_list(OpenJob *opened);
    void say_unread(iptv::StoreStatus why, bool again);
    // Not ok: retry_list() reads the file again.
    iptv::StoreStatus list_unread_ = iptv::StoreStatus::ok;
    void finish_open(Opening::For reason, bool refresh_asked);
    ResultFiles result_files(std::int64_t row, std::uint64_t source, const std::string &checks);
    bool checks_unwritten() const;
    // What playback or a check found out about the list shown (results_load).
    std::shared_ptr<ResultsJob> results_job_;
    unsigned results_tries_ = 0;         // as Opening::tries
    std::uint64_t results_again_us_ = 0; // as Opening::again_us
    bool results_due() const
    {
        return results_job_ || results_again_us_ != 0;
    }
    void read_results();
    void submit_results();
    void drop_results();
    void take_results();
    // A search result of the source being opened.
    struct AfterOpen
    {
        SearchResult result;
        iptv::Channel item;
    };
    std::optional<AfterOpen> after_open_;
    std::optional<SearchResult> search_navigation_;
    bool follow_search_result(const SearchResult &result, const iptv::Channel &item);
    bool save_programme(ProgrammeJob &job);
    bool import_found(const std::string &file);
    void poll_reads();

    // ---- catalog and lists ----
    iptv::Catalog catalog_;
    CatalogIndex index_; // of catalog_
    bool catalog_loaded_ = false;
    bool playlist_cache_needs_refresh_ = false;
    std::uint64_t saved_unix_ = 0;
    iptv::UserState user_;
    std::vector<ChannelHistory> channel_history_;
    std::vector<std::uint8_t> marks_; // by catalog index: a favorite, a recent channel
    std::vector<std::uint32_t> visible_;
    unsigned visible_count_ = 0;
    std::array<int, kLetterCount> letter_starts_{};
    unsigned revision_ = 0;
    Group group_ = Group::all;
    std::array<unsigned, kGroupCount> group_sizes_{};

    // ---- filters ----
    std::string query_;
    std::string country_;
    std::string category_;
    std::string language_;
    unsigned quality_ = kQualityAny;

    // ---- sources ----
    iptv::SourceKind active_source_ = iptv::SourceKind::BuiltIn;
    std::map<std::int64_t, SourceHealth> health_; // rows without one: saved or empty
    std::int64_t guide_edit_source_ = 0;
    // The address the keyboard is editing; empty adds one.
    std::int64_t host_edit_source_ = 0;
    std::string host_edit_url_;
    ChannelKey guide_edit_channel_;
    bool key_shown(const ChannelKey &channel) const;
    bool key_saved(const ChannelKey &channel) const;
    std::string custom_url_;
    std::string usb_root_ = "/mnt";
    iptv::XtreamCredentials xtream_;
    iptv::XtreamCredentials account_form_;
    PortalCredentials portal_, portal_form_;
    SavedSource local_source_, local_form_, http_form_;
    AccountStep account_step_ = AccountStep::none;
    bool account_prompt_pending_ = false;

    // ---- the download in progress ----
  public:
    // One channel list download; the inputs are copied as it is admitted, and it touches
    // nothing of the Model's but the routes and the file turns.
    struct RefreshJob final : jobs::Job
    {
        RefreshJob(Model *model, std::int64_t row)
            : Job(jobs::JobClass::channels, row), model(model)
        {
        }
        Model *model; // admitted() alone
        iptv::SourceKind kind = iptv::SourceKind::BuiltIn;
        std::int64_t saved_source_id = 0;
        SavedSource http, local;
        PortalCredentials portal;
        iptv::XtreamCredentials account;
        std::string url, cache_path, usb_root;
        ResultFiles results;
        ChannelNames names; // the index is sorted by them
        bool checks_read = true;
        std::uint64_t source_id = 0;
        HostRoutes *routes = nullptr;
        CacheGate *gate = nullptr;
        std::atomic<unsigned> count{0}; // channels read so far
        // The answer, read once ended.
        iptv::http::Status network = iptv::http::Status::not_initialized;
        iptv::http::FetchResult fetched{};
        iptv::ParseReport report{};
        iptv::Catalog catalog{};
        CatalogIndex index; // of catalog
        iptv::XtreamStatus account_status = iptv::XtreamStatus::ok;
        std::string account_stage;
        AccountInfo account_info{};
        std::string account_message;
        bool saved = false;
        std::string server_hint;
        bool admitted() override
        {
            model->prepare_refresh(*this);
            return true;
        }
        void run() override;
        void save(const Guide &written);
        void release_results() override
        {
            catalog = {};
            index = {};
        }
    };

  private:
    std::shared_ptr<RefreshJob> refresh_job_;
    bool refresh_again_ = false; // asked for while one runs: begins once it is taken in
    SourceHealth refresh_before_ = SourceHealth::empty;
    bool refresh_wait_told_ = false;
    // A download let go by close() whose save had completed: its file is read at the next open,
    // and owed until its list is shown.
    std::string saved_after_close_;

    // ---- server addresses ----
    std::map<std::int64_t, std::string> server_hints_;
    std::uint64_t next_health_flush_us_ = 0;
    // One address check; it owns all it touches.
    struct ProbeJob final : jobs::Job
    {
        explicit ProbeJob(Model *model) : Job(jobs::JobClass::address_check), model(model)
        {
        }
        Model *model;       // admitted() alone
        bool taken = false; // the probe is HostRoutes', and is handed back
        HostRoutes::Probe probe;
        std::string url;
        std::vector<std::pair<std::string, std::string>> others; // sign-in URL, address
        SavedSource http;
        // The answer, read once ended.
        HostRoutes::ProbeResult result = HostRoutes::ProbeResult::cancelled;
        std::string error;
        bool admitted() override
        {
            return model->prepare_probe(*this);
        }
        void run() override;
    };
    // Queued or running; those let go are reported once they end.
    std::shared_ptr<ProbeJob> probe_;
    std::vector<std::shared_ptr<ProbeJob>> probe_retired_;

    // ---- playback ----
    bool play_requested_ = false;
    PlayRequest play_request_;
    bool has_failure_ = false;
    PlaybackFailure failure_;               // its name and reason may be empty
    mutable PlaybackFailure failure_shown_; // worded, by failure()

    // ---- words ----
    Level level_ = Level::ready;
    ModelStatus status_ = ModelStatus::starting;
    StatusLine<ModelStatus> source_title_;
    StatusLine<ModelStatus> source_detail_;
    bool catalog_failed_ = false;
    StatusLine<ModelStatus> catalog_error_;
    std::vector<Notice> notices_;
};

} // namespace ptv
