// ProsperoTV - Saved sources, category visibility and favorite folders.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "iptv_catalog.h"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <utility>
#include <map>

struct sqlite3;
namespace iptv
{
class Catalog;
}

namespace ptv
{

enum class RefreshSchedule : int
{
    daily,
    weekly,
    manual
};
bool refresh_due(RefreshSchedule schedule, std::uint64_t saved, std::uint64_t now);
const char *schedule_name(RefreshSchedule schedule);

struct AccountInfo
{
    std::int64_t expires_unix = -1;
    std::int64_t max_connections = -1;
    std::int64_t checked_unix = 0;
};
// Positive: days remaining (rounded up) within one week, -1: expired, 0: no warning.
int account_expiry_notice(const AccountInfo &info, std::uint64_t now);

enum class HostHealth : int
{
    unknown,
    healthy,
    unhealthy
};
// One server address of a source; flags: 1 turned off by a credential change, 2 removed.
struct SourceHost
{
    std::string url;
    bool enabled = true;
    std::uint32_t flags = 0;
    HostHealth health{};
    std::int64_t last_ok = 0, last_fail = 0;
    std::string last_error;
    std::uint32_t failures = 0;
};
inline constexpr std::uint32_t kHostCredentialsChanged = 1, kHostRemoved = 2;

// IDs 1..4 are reserved for the original source slots. New sources use id 0
// until saved; an empty name is filled in with the default for its ID.
struct SavedSource
{
    std::int64_t id = 0;
    int kind = 0; // 0: no source, 1: playlist, 2: Xtream, 3: portal, 4: HDHomeRun, 5: Tvheadend
    std::string name;
    std::string url;
    std::string username;
    std::string password;
    std::string mac;
    RefreshSchedule schedule = RefreshSchedule::daily;
    AccountInfo account{};
    std::string user_agent{}, referrer{}, extra_headers{};
    // Filled from the library on load and save; save_source ignores both.
    std::vector<SourceHost> hosts{};
    std::uint64_t fingerprint = 0;
};
bool valid_source(const SavedSource &source, bool allow_default_name = false);

// All mutations are committed before callers update their in-memory state.
// The original catalog and favorites files remain readable by older releases.
bool completed_watch(std::string_view receipt, std::int64_t seconds, int result);

struct ChannelHistory
{
    std::int64_t first_seen = 0;
    std::int64_t watches = 0;
};

// Persisted in series_tracks.kind. Keep the original series values so existing
// preferences remain valid even when a movie and a series have the same ID.
enum class VodTrackKind
{
    series_audio = 0,
    series_subtitles = 1,
    movie_audio = 2,
    movie_subtitles = 3
};

// Track IDs belong to one stream. Match descriptive fields on the next play.
struct VodTrack
{
    std::string language, title;
    unsigned flags = 0;
    unsigned number = 0; // 1-based position, or 0 for an explicit Off choice.
};

struct ResumeItem
{
    iptv::Channel channel;
    std::string series;
    std::uint64_t position_us = 0, duration_us = 0;
};

class Library
{
  public:
    Library() = default;
    ~Library();
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;
    bool open(const std::string &path);
    bool close();
    bool ready() const
    {
        return db_ != nullptr;
    }
    std::vector<SavedSource> sources() const;
    // The one source writer: a new url replaces the primary, a duplicate is refused.
    bool save_source(SavedSource *source, std::uint64_t adopt_fingerprint = 0,
                     std::int64_t *duplicate_of = nullptr);
    // Replaces the address list of an Xtream source; keeps health of unchanged URLs.
    bool save_hosts(std::int64_t id, const std::vector<SourceHost> &hosts);
    // Stores the health of one address, matched by its stored URL.
    bool save_host_health(std::int64_t id, const SourceHost &host);
    bool remove_source(std::int64_t id);
    bool save_account_info(std::int64_t source, const AccountInfo &info);
    std::pair<int, int> guide_timing(std::int64_t source) const;
    bool set_guide_timing(std::int64_t source, int guide_minutes, int catchup_minutes);
    std::string guide_url(std::int64_t source) const;
    std::map<std::string, std::string> guide_mapping(std::int64_t source) const;
    bool set_guide_url(std::int64_t source, std::string_view url);
    bool set_guide_mapping(std::int64_t source, std::string_view channel,
                           std::string_view guide_id);
    std::int64_t selected_source() const;
    bool select_source(std::int64_t id);
    bool observe_channels(std::int64_t source, const iptv::Catalog &catalog, std::int64_t now);
    std::vector<ChannelHistory> channel_history(std::int64_t source,
                                                const iptv::Catalog &catalog) const;
    bool record_watch(std::int64_t source, std::string_view channel);
    bool clear_channel_history(std::int64_t source);
    bool remember_channel(std::int64_t source, std::string_view channel);
    std::pair<std::int64_t, std::string> last_channel() const;
    std::pair<std::uint64_t, std::uint64_t> playback_progress(std::string_view channel) const;
    bool remember_vod(std::int64_t source, std::uint64_t fingerprint,
                      const iptv::ChannelView &channel, std::string_view series,
                      std::int64_t updated);
    std::vector<ResumeItem> unfinished_vod(std::int64_t source, std::uint64_t fingerprint) const;
    // The episode of that show started last, whether or not it was finished;
    // its position is 0 when it was watched to the end.
    std::optional<ResumeItem> last_series_episode(std::int64_t source, std::uint64_t fingerprint,
                                                  std::string_view series) const;
    std::optional<VodTrack> vod_track(std::int64_t source, std::uint64_t fingerprint,
                                      std::string_view id, VodTrackKind kind) const;
    bool save_vod_track(std::int64_t source, std::uint64_t fingerprint, std::string_view id,
                        VodTrackKind kind, const VodTrack &track);
    bool forget_vod_track(std::int64_t source, std::uint64_t fingerprint, std::string_view id,
                          VodTrackKind kind);
    bool save_playback_progress(std::string_view channel, std::uint64_t position_us,
                                std::uint64_t duration_us);
    std::unordered_set<std::string> hidden_categories(std::uint64_t source) const;
    bool hide_category(std::uint64_t source, std::string_view category, bool hidden);
    std::map<std::string, std::string, std::less<>> channel_names(std::uint64_t source) const;
    bool rename_channel(std::uint64_t source, std::string_view channel, std::string_view name);
    std::unordered_set<std::string> hidden_channels(std::uint64_t source) const;
    bool hide_channel(std::uint64_t source, std::string_view channel, bool hidden);
    std::vector<std::string> channel_order(std::uint64_t source, bool favorites) const;
    bool save_channel_order(std::uint64_t source, bool favorites,
                            const std::vector<std::string> &ids);
    // 1: PIN required, 2: approved for kids. Rules include subcategories.
    std::map<std::string, int> category_rules(std::uint64_t source) const;
    bool set_category_rule(std::uint64_t source, std::string_view category, int rule);
    std::vector<std::string> folders() const;
    bool add_folder(std::string_view name);
    bool rename_folder(std::string_view name, std::string_view replacement);
    bool remove_folder(std::string_view name);
    std::unordered_set<std::string> folder_channels(std::string_view folder) const;
    bool put_in_folder(std::string_view folder, std::string_view channel, bool included);
    bool remove_from_folders(std::string_view channel);

  private:
    bool migrate_v1();
    bool reconcile_identities();
    sqlite3 *db_ = nullptr;
};

} // namespace ptv
