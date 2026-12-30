// ProsperoTV - Saved sources, category visibility and favorite folders.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/library.hpp"
#include "tv/usb_playlist.hpp"
#include "tv/source_identity.hpp"
#include "tv/workers.hpp"
#include "tv/diag.hpp"

#include "iptv_catalog.h"
#include "iptv_xtream.h"

#include <sqlite3.h>
#include <algorithm>
#include <optional>

// Xtream data follows the account, not its address; other kinds still reset on a new URL.
#define CREDENTIALS_CHANGED                                                                        \
    "OLD.kind<>NEW.kind OR OLD.username<>NEW.username OR OLD.password<>NEW.password"
#define ADDRESS_CHANGED " OR (NEW.kind<>2 AND OLD.url<>NEW.url)"
#define MAC_CHANGED " OR OLD.mac<>NEW.mac"
#define ACCOUNT_TRIGGER                                                                            \
    "account_source_changed AFTER UPDATE OF kind,url,username,password ON sources "                \
    "WHEN " CREDENTIALS_CHANGED ADDRESS_CHANGED                                                    \
    " BEGIN DELETE FROM account_info WHERE source=OLD.id; END;"
#define TIMING_TRIGGER                                                                             \
    "timing_source_changed AFTER UPDATE OF kind,url,username,password,mac ON sources "             \
    "WHEN " CREDENTIALS_CHANGED MAC_CHANGED ADDRESS_CHANGED                                        \
    " BEGIN DELETE FROM guide_timing WHERE source=OLD.id; END;"
#define GUIDE_TRIGGER                                                                              \
    "guide_source_changed AFTER UPDATE OF kind,url,username,password,mac ON sources "              \
    "WHEN " CREDENTIALS_CHANGED MAC_CHANGED ADDRESS_CHANGED                                        \
    " BEGIN DELETE FROM source_guide WHERE source=OLD.id;"                                         \
    " DELETE FROM guide_mapping WHERE source=OLD.id; END;"
#define RESUME_TRIGGER                                                                             \
    "resume_source_changed AFTER UPDATE ON sources WHEN " CREDENTIALS_CHANGED                      \
        MAC_CHANGED ADDRESS_CHANGED " BEGIN DELETE FROM resume_items WHERE source=OLD.id; END;"
// Marks the identity for reconcile_identities, which keeps the old fingerprint until then.
#define IDENTITY_TRIGGER                                                                           \
    "identity_source_changed AFTER UPDATE OF kind,url,username,password,mac ON sources "           \
    "WHEN " CREDENTIALS_CHANGED MAC_CHANGED ADDRESS_CHANGED                                        \
    " BEGIN UPDATE source_identity SET stale=1 WHERE source=OLD.id; END;"

// Library v2: choices and refresh state follow the account, as the data triggers above do. A slot
// reset (any build) empties the URL and turns the slot back on.
#define V2_CHANGED_TRIGGER                                                                         \
    "v2_source_changed AFTER UPDATE ON sources WHEN " CREDENTIALS_CHANGED                          \
        MAC_CHANGED ADDRESS_CHANGED " BEGIN DELETE FROM version_choice WHERE source=OLD.id;"       \
    " DELETE FROM copy_choice WHERE source=OLD.id;"                                                \
    " DELETE FROM store_migration WHERE source=OLD.id;"                                            \
    " UPDATE source_prefs SET outcome=0,outcome_unix=NULL,ok_unix=NULL WHERE "                     \
    "source=OLD.id;"                                                                               \
    " UPDATE source_prefs SET enabled=1 WHERE source=OLD.id AND NEW.url=''; END;"
// Also covers a connection without foreign keys.
#define V2_REMOVED_TRIGGER                                                                         \
    "v2_source_removed AFTER DELETE ON sources BEGIN"                                              \
    " DELETE FROM source_prefs WHERE source=OLD.id;"                                               \
    " DELETE FROM version_choice WHERE source=OLD.id;"                                             \
    " DELETE FROM copy_choice WHERE source=OLD.id;"                                                \
    " DELETE FROM store_migration WHERE source=OLD.id; END;"
// Rows without preferences go last, on, by id. One statement: the SELECT reads source_prefs
// before any row goes in.
#define V2_FILL_PREFS                                                                              \
    "INSERT OR IGNORE INTO source_prefs(source,position) SELECT id,(SELECT "                       \
    "IFNULL(MAX(position)+1,0) FROM source_prefs)+(SELECT count(*) FROM sources o WHERE "          \
    "o.id<s.id AND NOT EXISTS(SELECT 1 FROM source_prefs p WHERE p.source=o.id)) FROM sources s "  \
    "WHERE NOT EXISTS(SELECT 1 FROM source_prefs p WHERE p.source=s.id)"

namespace ptv
{
namespace
{
class Statement
{
    jobs::DiskScope disk_{jobs::Disk::small, "Library statement"}; // first: times it all

  public:
    Statement(sqlite3 *db, const char *sql)
    {
        if (db != nullptr && sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        {
            sqlite3_finalize(stmt);
            stmt = nullptr;
        }
    }
    ~Statement()
    {
        sqlite3_finalize(stmt);
    }
    bool text(int at, std::string_view value)
    {
        return stmt != nullptr &&
               sqlite3_bind_text(stmt, at, value.empty() ? "" : value.data(),
                                 static_cast<int>(value.size()), SQLITE_TRANSIENT) == SQLITE_OK;
    }
    bool integer(int at, std::int64_t value)
    {
        return stmt != nullptr && sqlite3_bind_int64(stmt, at, value) == SQLITE_OK;
    }
    bool done()
    {
        return stmt != nullptr && sqlite3_step(stmt) == SQLITE_DONE;
    }
    bool row()
    {
        last = stmt != nullptr ? sqlite3_step(stmt) : SQLITE_ERROR;
        return last == SQLITE_ROW;
    }
    // After row() said false: every row was read, not cut short by an error.
    bool finished() const
    {
        return last == SQLITE_DONE;
    }
    std::string string(int at) const
    {
        const auto *value = sqlite3_column_text(stmt, at);
        return value == nullptr ? std::string() : reinterpret_cast<const char *>(value);
    }
    sqlite3_stmt *stmt = nullptr;
    int last = SQLITE_OK;
};

// A uint64 hash or fingerprint in an INTEGER column: the same bits, written and read alike.
std::int64_t stored_key(std::uint64_t key)
{
    return static_cast<std::int64_t>(key);
}

// The stored text of the v2 triggers, as CREATE TRIGGER leaves it in sqlite_master.
constexpr std::string_view without_semicolon(std::string_view sql)
{
    return sql.substr(0, sql.size() - 1);
}
constexpr std::string_view kChangedSql = without_semicolon("CREATE TRIGGER " V2_CHANGED_TRIGGER);
constexpr std::string_view kRemovedSql = without_semicolon("CREATE TRIGGER " V2_REMOVED_TRIGGER);
constexpr std::string_view kCopyChoiceShape =
    "copy_key INTEGER 1 - 1;country TEXT 1 '' 2;source INTEGER 1 - 0;item TEXT 1 - 0;"
    "chosen INTEGER 0 - 0;";
constexpr std::string_view kStoreMigrationShape =
    "source INTEGER 0 - 1;source_fp INTEGER 1 - 2;list TEXT 0 - 3;tries INTEGER 1 0 0;"
    "last_try INTEGER 0 - 0;";

// What migrate_v2 finds; whole: nothing to make again.
struct V2State
{
    bool read = false;
    int tables = 0, triggers = 0, trigger_text = 0;
    bool copy_shape = true, migration_shape = true; // true when absent: nothing to drop
    bool whole() const
    {
        return tables == 4 && triggers == 2 && trigger_text == 2 && copy_shape && migration_shape;
    }
};

// The stored country: upper case, so "gb" and "GB" are one group. Empty when unusable.
std::optional<std::string> country_key(std::string_view country)
{
    if (country.size() > 16 || !std::all_of(country.begin(), country.end(),
                                            [](unsigned char c) { return c > 32 && c < 127; }))
    {
        diag::event("copy choice country rejected (%zu bytes)", country.size());
        return std::nullopt;
    }
    std::string key(country);
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c)
                   { return static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c); });
    return key;
}

bool valid_text(std::string_view text, std::size_t max)
{
    return !text.empty() && text.size() <= max &&
           std::none_of(text.begin(), text.end(),
                        [](unsigned char c) { return c < 32 || c == 127; });
}

// The caller holds a write transaction until the INSERT advances the sequence.
std::int64_t next_source_id(sqlite3 *db)
{
    Statement query(db, "SELECT last_id+1 FROM source_id_sequence WHERE singleton=1 "
                        "AND last_id<9223372036854775807");
    return query.row() ? sqlite3_column_int64(query.stmt, 0) : 0;
}

bool valid_series(std::string_view series)
{
    // Playlist shows use category + newline + title as their internal series key.
    const auto separator = series.find('\n');
    return separator == std::string_view::npos
               ? valid_text(series, 256)
               : (!separator || valid_text(series.substr(0, separator), 2048)) &&
                     valid_text(series.substr(separator + 1), 2048);
}

bool valid_track_key(std::string_view id, VodTrackKind kind)
{
    switch (kind)
    {
    case VodTrackKind::series_audio:
    case VodTrackKind::series_subtitles:
        return valid_series(id);
    case VodTrackKind::movie_audio:
    case VodTrackKind::movie_subtitles:
        return valid_text(id, 1024); // Same channel ID as playback progress.
    }
    return false;
}

bool valid_resume(const iptv::ChannelView &channel, std::string_view series)
{
    std::string canonical;
    const auto optional = [](std::string_view value, std::size_t limit)
    { return value.empty() || valid_text(value, limit); };
    if (!valid_text(channel.id, 1024) || !valid_text(channel.name, 2048) ||
        channel.url.size() > 4096 || !iptv::CanonicalizeStreamUrl(channel.url, &canonical) ||
        !optional(channel.tvg_logo, 4096) || !optional(channel.group_title, 2048) ||
        (!series.empty() && !valid_series(series)) || !optional(channel.http_user_agent, 4096) ||
        !optional(channel.http_referrer, 4096) || !optional(channel.tvg_id, 2048) ||
        channel.alternate_urls.size() > 3 || channel.alternate_group_titles.size() > 4)
        return false;
    for (auto value : channel.alternate_urls)
        if (value.size() > 4096 || !iptv::CanonicalizeStreamUrl(value, &canonical))
            return false;
    for (auto value : channel.alternate_group_titles)
        if (!optional(value, 2048))
            return false;
    return true;
}

// One resume row: the twenty saved columns, then the position and duration
// joined from playback_progress. Empty when the row no longer makes sense.
std::optional<ResumeItem> read_resume(const Statement &query, std::uint64_t fingerprint)
{
    ResumeItem item;
    auto &channel = item.channel;
    channel.id = query.string(0);
    channel.source_id = fingerprint;
    channel.name = query.string(4);
    channel.url = query.string(5);
    channel.tvg_logo = query.string(6);
    channel.group_title = query.string(7);
    channel.adult = sqlite3_column_int(query.stmt, 8) != 0;
    item.series = query.string(9);
    channel.http_user_agent = query.string(10);
    channel.http_referrer = query.string(11);
    channel.tvg_id = query.string(12);
    channel.media_kind = item.series.empty() ? iptv::MediaKind::movie : iptv::MediaKind::episode;
    for (int i = 13; i < 16; ++i)
        if (auto value = query.string(i); !value.empty())
            channel.alternate_urls.push_back(std::move(value));
    for (int i = 16; i < 20; ++i)
        if (auto value = query.string(i); !value.empty())
            channel.alternate_group_titles.push_back(std::move(value));
    const auto position = sqlite3_column_int64(query.stmt, 20);
    const auto duration = sqlite3_column_int64(query.stmt, 21);
    if (position < 0 || duration < 0 || position > INT64_MAX / 4 || duration > INT64_MAX / 4 ||
        !valid_resume(channel, item.series))
        return std::nullopt;
    item.position_us = static_cast<std::uint64_t>(position);
    item.duration_us = static_cast<std::uint64_t>(duration);
    return item;
}

std::string fingerprint_text(std::uint64_t fingerprint)
{
    return std::to_string(fingerprint);
}

std::uint64_t parse_fingerprint(const std::string &text)
{
    std::uint64_t value = 0;
    for (const char c : text)
    {
        const auto digit = static_cast<unsigned>(c - '0');
        if (c < '0' || c > '9' || value > (UINT64_MAX - digit) / 10)
            return 0;
        value = value * 10 + digit;
    }
    return value;
}

// The identity-bearing columns of a stored row.
SavedSource stored_row(const Statement &query, int first)
{
    SavedSource source;
    source.id = sqlite3_column_int64(query.stmt, first);
    source.kind = sqlite3_column_int(query.stmt, first + 1);
    source.url = query.string(first + 2);
    source.username = query.string(first + 3);
    source.password = query.string(first + 4);
    source.mac = query.string(first + 5);
    return source;
}

// In a transaction: seeds new identities; a changed account keeps PIN locks, backups go off.
bool reconcile_identity_rows(sqlite3 *db)
{
    std::vector<std::pair<SavedSource, std::string>> rows;
    {
        Statement query(db, "SELECT s.id,s.kind,s.url,s.username,s.password,s.mac,"
                            "IFNULL(i.fingerprint,''),i.source IS NULL FROM sources s LEFT JOIN "
                            "source_identity i ON i.source=s.id WHERE i.source IS NULL OR "
                            "i.stale<>0");
        if (!query.stmt)
            return false;
        while (query.row())
            rows.emplace_back(stored_row(query, 0),
                              sqlite3_column_int(query.stmt, 7) ? std::string() : query.string(6));
    }
    for (const auto &[row, old] : rows)
    {
        const auto fresh = fingerprint_text(legacy_fingerprint(row));
        if (old.empty())
        {
            Statement seed(db, "INSERT OR REPLACE INTO source_identity VALUES(?1,?2,0)");
            if (!seed.integer(1, row.id) || !seed.text(2, fresh) || !seed.done())
                return false;
            continue;
        }
        if (old != fresh)
        {
            // Fail-safe: only PIN rules travel; kids approvals stay with the old account.
            Statement rules(db, "INSERT OR REPLACE INTO category_rules SELECT ?2,category,1 FROM "
                                "category_rules WHERE source=?1 AND rule=1");
            if (!rules.text(1, old) || !rules.text(2, fresh) || !rules.done())
                return false;
        }
        if (!row.url.empty())
        {
            // New credentials must not reach the previous provider's other servers.
            Statement hosts(db, "UPDATE source_hosts SET enabled=0,flags=flags|1 WHERE source=?1 "
                                "AND url<>?2 AND enabled=1 AND flags&2=0");
            if (!hosts.integer(1, row.id) || !hosts.text(2, row.url) || !hosts.done())
                return false;
        }
        Statement settle(db, "UPDATE source_identity SET fingerprint=?2,stale=0 WHERE source=?1");
        if (!settle.integer(1, row.id) || !settle.text(2, fresh) || !settle.done())
            return false;
    }
    return true;
}

// In a transaction: PIN locks also go under the key an older build derives from the primary.
bool lock_for_older_builds(sqlite3 *db, std::int64_t id)
{
    std::optional<SavedSource> row;
    std::string current;
    {
        Statement query(db, "SELECT s.id,s.kind,s.url,s.username,s.password,s.mac,i.fingerprint "
                            "FROM sources s JOIN source_identity i ON i.source=s.id WHERE s.id=?1");
        if (!query.integer(1, id))
            return false;
        if (!query.row())
            return true;
        row = stored_row(query, 0);
        current = query.string(6);
    }
    if (row->kind != 2 || row->url.empty())
        return true;
    const auto older = fingerprint_text(legacy_fingerprint(*row));
    if (older == current)
        return true;
    Statement rules(db, "INSERT OR REPLACE INTO category_rules SELECT ?2,category,1 FROM "
                        "category_rules WHERE source=?1 AND rule=1");
    return rules.text(1, current) && rules.text(2, older) && rules.done();
}

std::vector<SourceHost> load_hosts(sqlite3 *db, std::int64_t source)
{
    std::vector<SourceHost> hosts;
    Statement query(db, "SELECT url,enabled,flags,health,last_ok,last_fail,last_error,failures "
                        "FROM source_hosts WHERE source=?1 ORDER BY position,rowid LIMIT 64");
    if (!query.integer(1, source))
        return hosts;
    while (query.row())
    {
        SourceHost host;
        host.url = query.string(0);
        host.enabled = sqlite3_column_int(query.stmt, 1) != 0;
        host.flags = static_cast<std::uint32_t>(sqlite3_column_int64(query.stmt, 2)) & 3u;
        const int health = sqlite3_column_int(query.stmt, 3);
        host.health =
            health >= 0 && health <= 2 ? static_cast<HostHealth>(health) : HostHealth::unknown;
        host.last_ok = sqlite3_column_int64(query.stmt, 4);
        host.last_fail = sqlite3_column_int64(query.stmt, 5);
        host.last_error = query.string(6);
        if (host.last_error.size() > 256)
            host.last_error.resize(256);
        host.failures = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(sqlite3_column_int64(query.stmt, 7), 0, 1000000));
        hosts.push_back(std::move(host));
    }
    return hosts;
}

std::uint64_t load_fingerprint(sqlite3 *db, const SavedSource &source)
{
    Statement query(db, "SELECT fingerprint FROM source_identity WHERE source=?1");
    if (query.integer(1, source.id) && query.row())
        if (const auto value = parse_fingerprint(query.string(0)))
            return value;
    return legacy_fingerprint(source);
}

// Positions become 0..n-1 in their current order; rows already there are not written.
bool renumber_hosts(sqlite3 *db, std::int64_t source)
{
    std::vector<std::pair<std::string, std::int64_t>> rows;
    {
        Statement query(db, "SELECT url,position FROM source_hosts WHERE source=?1 ORDER BY "
                            "position,rowid");
        if (!query.integer(1, source))
            return false;
        while (query.row())
            rows.emplace_back(query.string(0), sqlite3_column_int64(query.stmt, 1));
    }
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        if (rows[i].second == static_cast<std::int64_t>(i))
            continue;
        Statement move(db, "UPDATE source_hosts SET position=?3 WHERE source=?1 AND url=?2");
        if (!move.integer(1, source) || !move.text(2, rows[i].first) ||
            !move.integer(3, static_cast<std::int64_t>(i)) || !move.done())
            return false;
    }
    return true;
}

// The first enabled address that was not removed, or empty.
std::string first_enabled_host(sqlite3 *db, std::int64_t source)
{
    Statement query(db, "SELECT url FROM source_hosts WHERE source=?1 AND enabled=1 AND "
                        "flags&2=0 ORDER BY position,rowid LIMIT 1");
    return query.integer(1, source) && query.row() ? query.string(0) : std::string();
}

// In a transaction: keeps `url` first enabled; a new primary replaces the old one in place.
bool reconcile_hosts(sqlite3 *db, std::int64_t source, int kind, const std::string &previous,
                     const std::string &url)
{
    if (url.empty())
    {
        Statement clear(db, "DELETE FROM source_hosts WHERE source=?1");
        return clear.integer(1, source) && clear.done();
    }
    if (!previous.empty() && previous != url)
    {
        // The new address may already be a backup: it merges into the primary's slot.
        std::vector<std::string> merged;
        {
            Statement query(db, "SELECT url FROM source_hosts WHERE source=?1 AND url<>?2");
            if (!query.integer(1, source) || !query.text(2, previous))
                return false;
            while (query.row())
                if (auto other = query.string(0); same_address(kind, other, url))
                    merged.push_back(std::move(other));
        }
        for (const auto &other : merged)
        {
            Statement drop(db, "DELETE FROM source_hosts WHERE source=?1 AND url=?2");
            if (!drop.integer(1, source) || !drop.text(2, other) || !drop.done())
                return false;
        }
        Statement replace(db, "UPDATE source_hosts SET url=?3,enabled=1,flags=0,health=0,"
                              "last_ok=0,last_fail=0,last_error='',failures=0 WHERE source=?1 AND "
                              "url=?2");
        if (!replace.integer(1, source) || !replace.text(2, previous) || !replace.text(3, url) ||
            !replace.done())
            return false;
    }
    Statement add(db, "INSERT OR IGNORE INTO source_hosts(source,url,position,enabled) SELECT "
                      "?1,?2,IFNULL(MIN(position),0)-1,1 FROM source_hosts WHERE source=?1");
    if (!add.integer(1, source) || !add.text(2, url) || !add.done())
        return false;
    Statement first(db, "UPDATE source_hosts SET position=(SELECT MIN(h.position)-1 FROM "
                        "source_hosts h WHERE h.source=?1),enabled=1,flags=flags&~2 WHERE "
                        "source=?1 AND url=?2 AND (enabled=0 OR flags&2 OR EXISTS(SELECT 1 FROM "
                        "source_hosts h WHERE h.source=?1 AND h.enabled=1 AND h.flags&2=0 AND "
                        "h.position<source_hosts.position))");
    if (!first.integer(1, source) || !first.text(2, url) || !first.done())
        return false;
    if (kind != 2)
    {
        Statement others(db, "DELETE FROM source_hosts WHERE source=?1 AND url<>?2");
        if (!others.integer(1, source) || !others.text(2, url) || !others.done())
            return false;
    }
    return renumber_hosts(db, source);
}

// Another row with the same account: kind, credentials and an address or fingerprint; else 0.
std::int64_t find_duplicate(sqlite3 *db, std::int64_t id, const SavedSource &candidate,
                            std::uint64_t adopt)
{
    const auto legacy = fingerprint_text(legacy_fingerprint(candidate));
    const auto adopted = adopt ? fingerprint_text(adopt) : std::string();
    std::vector<std::pair<std::int64_t, std::string>> rows;
    {
        Statement query(db, "SELECT s.id,s.url,IFNULL(i.fingerprint,'') FROM sources s LEFT JOIN "
                            "source_identity i ON i.source=s.id WHERE s.id<>?1 AND s.kind=?2 AND "
                            "s.username=?3 AND s.password=?4 AND s.mac=?5 AND s.url<>'' ORDER BY "
                            "s.id");
        if (!query.integer(1, id) || !query.integer(2, candidate.kind) ||
            !query.text(3, candidate.username) || !query.text(4, candidate.password) ||
            !query.text(5, candidate.mac))
            return 0;
        while (query.row())
        {
            const auto other = sqlite3_column_int64(query.stmt, 0);
            const auto fingerprint = query.string(2);
            if (fingerprint == legacy || (!adopted.empty() && fingerprint == adopted) ||
                same_address(candidate.kind, query.string(1), candidate.url))
                return other;
            rows.emplace_back(other, std::string());
        }
    }
    for (const auto &row : rows)
    {
        Statement hosts(db, "SELECT url FROM source_hosts WHERE source=?1");
        if (!hosts.integer(1, row.first))
            continue;
        while (hosts.row())
            if (same_address(candidate.kind, hosts.string(0), candidate.url))
                return row.first;
    }
    return 0;
}

} // namespace

int account_expiry_notice(const AccountInfo &info, std::uint64_t now)
{
    if (!now || info.expires_unix <= 0)
        return 0;
    const auto expiry = static_cast<std::uint64_t>(info.expires_unix);
    if (expiry <= now)
        return -1;
    const auto remaining = expiry - now;
    return remaining <= 7u * 86400u ? static_cast<int>((remaining + 86399u) / 86400u) : 0;
}

bool valid_source(const SavedSource &source, bool allow_default_name)
{
    const bool default_name = allow_default_name && source.name.empty();
    if (source.id < 0 || source.kind < 0 || source.kind > 5 ||
        (!default_name && !valid_text(source.name, 128)) ||
        source.schedule < RefreshSchedule::daily || source.schedule > RefreshSchedule::manual)
        return false;
    std::string referer_url;
    if (!iptv::http::ParseExtraHeaders(source.extra_headers))
        return false;
    if ((!source.user_agent.empty() && !valid_text(source.user_agent, 512)) ||
        (!source.referrer.empty() && (!valid_text(source.referrer, 2048) ||
                                      !iptv::CanonicalizeStreamUrl(source.referrer, &referer_url))))
        return false;
    if (source.kind == 0)
        return source.id == 1;
    // An original source slot may remain unconfigured after migration.
    if (source.kind <= 3 && source.id == source.kind + 1 && source.url.empty())
        return source.username.empty() && source.password.empty() && source.mac.empty();
    if (source.kind == 1 && usb_playlist_path(source.url))
        return source.username.empty() && source.password.empty() && source.mac.empty();
    std::string normalized;
    if (!iptv::CanonicalizeStreamUrl(source.url, &normalized) || source.url.size() > 4096)
        return false;
    if (source.kind == 2)
        return iptv::ValidateXtreamCredentials({source.url, source.username, source.password});
    if (source.kind == 5)
        return (source.username.empty() ? source.password.empty()
                                        : valid_text(source.username, 255) &&
                                              source.username.find(':') == std::string::npos) &&
               (source.password.empty() || valid_text(source.password, 255));
    if (source.kind == 3)
    {
        if (source.mac.size() != 17)
            return false;
        for (std::size_t i = 0; i < source.mac.size(); ++i)
        {
            const char c = source.mac[i];
            if (i % 3 == 2
                    ? c != ':'
                    : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                return false;
        }
    }
    return true;
}
bool refresh_due(RefreshSchedule schedule, std::uint64_t saved, std::uint64_t now)
{
    if (saved == 0)
        return true;
    if (schedule == RefreshSchedule::manual || now == 0 || now < saved)
        return false;
    const std::uint64_t interval = schedule == RefreshSchedule::weekly ? 7u * 86400u : 86400u;
    return now - saved >= interval;
}

const char *schedule_name(RefreshSchedule schedule)
{
    switch (schedule)
    {
    case RefreshSchedule::weekly:
        return "Weekly";
    case RefreshSchedule::manual:
        return "Only when asked";
    default:
        return "Daily";
    }
}

Library::~Library()
{
    close();
}

bool Library::close()
{
    if (sqlite3_close(db_) != SQLITE_OK)
        return false;
    db_ = nullptr;
    return true;
}

bool Library::open(const std::string &path)
{
    if (db_ != nullptr)
        return true;
    const jobs::DiskScope disk(jobs::Disk::small, "Library::open");
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK)
    {
        sqlite3_close(db);
        return false;
    }
    constexpr const char *schema =
        "PRAGMA foreign_keys=ON; BEGIN;"
        "CREATE TABLE IF NOT EXISTS channel_history (source INTEGER NOT NULL, channel TEXT NOT "
        "NULL, first_seen INTEGER NOT NULL, watches INTEGER NOT NULL DEFAULT 0, PRIMARY "
        "KEY(source,channel));"
        "CREATE TABLE IF NOT EXISTS sources (id INTEGER PRIMARY KEY,kind INTEGER NOT NULL,"
        "name TEXT NOT NULL,url TEXT NOT NULL,username TEXT NOT NULL,password TEXT NOT NULL,"
        "mac TEXT NOT NULL,schedule INTEGER NOT NULL CHECK(schedule BETWEEN 0 AND 2));"
        "CREATE TABLE IF NOT EXISTS source_id_sequence (singleton INTEGER PRIMARY KEY "
        "CHECK(singleton=1),last_id INTEGER NOT NULL CHECK(last_id>=4));"
        "INSERT OR IGNORE INTO source_id_sequence SELECT 1,MAX(4,COALESCE(MAX(id),4)) FROM sources;"
        "CREATE TRIGGER IF NOT EXISTS source_id_inserted AFTER INSERT ON sources "
        "WHEN NEW.id>4 BEGIN UPDATE source_id_sequence SET last_id=NEW.id "
        "WHERE singleton=1 AND last_id<NEW.id; END;"
        "CREATE TABLE IF NOT EXISTS source_extra_headers (source INTEGER PRIMARY KEY REFERENCES "
        "sources(id)"
        " ON DELETE CASCADE,headers TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS source_http (source INTEGER PRIMARY KEY REFERENCES sources(id)"
        " ON DELETE CASCADE,user_agent TEXT NOT NULL,referrer TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS source_hosts (source INTEGER NOT NULL REFERENCES sources(id) "
        "ON DELETE CASCADE,url TEXT NOT NULL,position INTEGER NOT NULL,enabled INTEGER NOT NULL "
        "DEFAULT 1 CHECK(enabled IN(0,1)),flags INTEGER NOT NULL DEFAULT 0,health INTEGER NOT NULL "
        "DEFAULT 0 CHECK(health BETWEEN 0 AND 2),last_ok INTEGER NOT NULL DEFAULT 0,last_fail "
        "INTEGER NOT NULL DEFAULT 0,last_error TEXT NOT NULL DEFAULT '',failures INTEGER NOT NULL "
        "DEFAULT 0,PRIMARY KEY(source,url));"
        "CREATE TABLE IF NOT EXISTS source_identity (source INTEGER PRIMARY KEY REFERENCES "
        "sources(id) ON DELETE CASCADE,fingerprint TEXT NOT NULL,stale INTEGER NOT NULL DEFAULT 0);"
        "CREATE TRIGGER IF NOT EXISTS " IDENTITY_TRIGGER
        // Repairs what an older build left: a reset slot, a new or reused primary address.
        "DELETE FROM source_hosts WHERE source IN (SELECT id FROM sources WHERE url='');"
        "INSERT OR IGNORE INTO source_hosts(source,url,position,enabled) SELECT id,url,(SELECT "
        "IFNULL(MIN(h.position),0)-1 FROM source_hosts h WHERE h.source=sources.id),1 FROM sources "
        "WHERE url<>'';"
        "UPDATE source_hosts SET position=(SELECT MIN(h.position)-1 FROM source_hosts h WHERE "
        "h.source=source_hosts.source),enabled=1,flags=flags&~2 WHERE EXISTS(SELECT 1 FROM "
        "sources s WHERE s.id=source_hosts.source AND s.url=source_hosts.url) AND (enabled=0 OR "
        "flags&2 OR EXISTS(SELECT 1 FROM source_hosts h WHERE h.source=source_hosts.source AND "
        "h.enabled=1 AND h.flags&2=0 AND h.position<source_hosts.position));"
        // Only Xtream keeps other addresses.
        "DELETE FROM source_hosts WHERE NOT EXISTS(SELECT 1 FROM sources s WHERE "
        "s.id=source_hosts.source AND (s.kind=2 OR s.url=source_hosts.url));"
        "CREATE TABLE IF NOT EXISTS account_info (source INTEGER PRIMARY KEY REFERENCES sources(id)"
        " ON DELETE CASCADE,expires INTEGER NOT NULL,connections INTEGER NOT NULL,checked INTEGER "
        "NOT NULL);"
        "CREATE TRIGGER IF NOT EXISTS " ACCOUNT_TRIGGER
        "CREATE TABLE IF NOT EXISTS guide_timing (source INTEGER PRIMARY KEY REFERENCES "
        "sources(id) ON DELETE CASCADE,guide_minutes INTEGER NOT NULL CHECK(guide_minutes BETWEEN "
        "-720 AND 720),catchup_minutes INTEGER NOT NULL CHECK(catchup_minutes BETWEEN -720 AND "
        "720));"
        "CREATE TRIGGER IF NOT EXISTS " TIMING_TRIGGER
        "CREATE TABLE IF NOT EXISTS source_guide (source INTEGER PRIMARY KEY REFERENCES "
        "sources(id) "
        "ON DELETE CASCADE,url TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS guide_mapping (source INTEGER REFERENCES sources(id) ON DELETE "
        "CASCADE,channel TEXT NOT NULL,guide_id TEXT NOT NULL,PRIMARY KEY(source,channel));"
        "CREATE TRIGGER IF NOT EXISTS " GUIDE_TRIGGER
        "CREATE TRIGGER IF NOT EXISTS history_source_removed AFTER DELETE ON sources BEGIN "
        "DELETE FROM channel_history WHERE source=OLD.id; END;"
        "CREATE TABLE IF NOT EXISTS selection (singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        "source INTEGER REFERENCES sources(id) ON DELETE SET NULL);"
        "CREATE TABLE IF NOT EXISTS last_channel (singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
        "source INTEGER REFERENCES sources(id) ON DELETE SET NULL,channel TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS hidden_categories (source TEXT NOT NULL,category TEXT NOT NULL,"
        "PRIMARY KEY(source,category));"
        "CREATE TABLE IF NOT EXISTS channel_names (source TEXT NOT NULL,channel TEXT NOT NULL,"
        "name TEXT NOT NULL,PRIMARY KEY(source,channel));"
        "CREATE TABLE IF NOT EXISTS channel_order (source TEXT NOT NULL,favorites INTEGER NOT NULL,"
        "channel TEXT NOT NULL,position INTEGER NOT NULL,PRIMARY KEY(source,favorites,channel));"
        "CREATE TABLE IF NOT EXISTS hidden_channels (source TEXT NOT NULL,channel TEXT NOT NULL,"
        "PRIMARY KEY(source,channel));"
        "CREATE TABLE IF NOT EXISTS category_rules (source TEXT NOT NULL,category TEXT NOT NULL,"
        "rule INTEGER NOT NULL CHECK(rule IN(1,2)),PRIMARY KEY(source,category));"
        "CREATE TABLE IF NOT EXISTS playback_progress (channel TEXT PRIMARY KEY,"
        "position INTEGER NOT NULL CHECK(position>=0),duration INTEGER NOT NULL "
        "CHECK(duration>=0));"
        // The historical series column holds the series ID or movie ID, scoped by kind.
        "CREATE TABLE IF NOT EXISTS series_tracks ("
        "source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,"
        "fingerprint TEXT NOT NULL,series TEXT NOT NULL,kind INTEGER NOT NULL,"
        "language TEXT NOT NULL,title TEXT NOT NULL,flags INTEGER NOT NULL,number INTEGER NOT NULL,"
        "PRIMARY KEY(source,fingerprint,series,kind));"
        // Replace the single-address trigger from earlier track preference builds.
        "DROP TRIGGER IF EXISTS tracks_source_changed;"
        "CREATE TRIGGER IF NOT EXISTS series_tracks_source_changed AFTER UPDATE ON sources "
        "WHEN " CREDENTIALS_CHANGED MAC_CHANGED ADDRESS_CHANGED
        " BEGIN DELETE FROM series_tracks WHERE source=OLD.id; END;"
        "CREATE TABLE IF NOT EXISTS resume_items (channel TEXT PRIMARY KEY,"
        "source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,fingerprint TEXT NOT "
        "NULL,"
        "updated INTEGER NOT NULL,name TEXT NOT NULL,url TEXT NOT NULL,logo TEXT NOT NULL,"
        "category TEXT NOT NULL,adult INTEGER NOT NULL,series TEXT NOT NULL,agent TEXT NOT NULL,"
        "referrer TEXT NOT NULL,tvg_id TEXT NOT NULL,url1 TEXT NOT NULL,url2 TEXT NOT NULL,"
        "url3 TEXT NOT NULL,group1 TEXT NOT NULL,group2 TEXT NOT NULL,group3 TEXT NOT NULL,"
        "group4 TEXT NOT NULL);"
        "CREATE TRIGGER IF NOT EXISTS " RESUME_TRIGGER
        "CREATE TABLE IF NOT EXISTS folders (name TEXT PRIMARY KEY);"
        "CREATE TABLE IF NOT EXISTS folder_channels (folder TEXT NOT NULL REFERENCES folders(name)"
        " ON DELETE CASCADE ON UPDATE CASCADE,channel TEXT NOT NULL,PRIMARY KEY(folder,channel));"
        "COMMIT;";
    if (sqlite3_exec(db, schema, nullptr, nullptr, nullptr) != SQLITE_OK)
    {
        sqlite3_close(db);
        return false;
    }
    db_ = db;
    if (!migrate_v1() || !reconcile_identities())
    {
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    // Neither stops the library opening: without v2 it reads as an older build left it.
    if (!migrate_v2())
        diag::event("library v2 migration failed; retried on the next open");
    else if (!fill_source_prefs())
        diag::event("library source preferences not filled");
    return true;
}

// Rewrites the data triggers once so an Xtream address edit keeps its data.
bool Library::migrate_v1()
{
    {
        Statement version(db_, "PRAGMA user_version");
        if (!version.row())
            return false;
        if (sqlite3_column_int(version.stmt, 0) >= 1)
            return true;
    }
    constexpr const char *script =
        "BEGIN IMMEDIATE;"
        "DROP TRIGGER IF EXISTS account_source_changed;"
        "CREATE TRIGGER " ACCOUNT_TRIGGER "DROP TRIGGER IF EXISTS timing_source_changed;"
        "CREATE TRIGGER " TIMING_TRIGGER "DROP TRIGGER IF EXISTS guide_source_changed;"
        "CREATE TRIGGER " GUIDE_TRIGGER "DROP TRIGGER IF EXISTS resume_source_changed;"
        "CREATE TRIGGER " RESUME_TRIGGER "PRAGMA user_version=1;"
        "COMMIT;";
    if (sqlite3_exec(db_, script, nullptr, nullptr, nullptr) == SQLITE_OK)
        return true;
    (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

// Additive: new tables and triggers only, so an older build still opens and edits the library.
// Decided from sqlite_master: a trigger whose table is gone fails every write to sources, and one
// whose text differs is an older rule. copy_choice and store_migration hold only choices, so a
// wrong shape is rebuilt. A later version owns the schema: it is never repaired here.
bool Library::migrate_v2()
{
    int version = 0;
    {
        Statement query(db_, "PRAGMA user_version");
        if (!query.row())
            return false;
        version = sqlite3_column_int(query.stmt, 0);
    }
    const auto state = [this]
    {
        V2State result;
        // A view of a table's name is not the table.
        Statement tables(db_, "SELECT name FROM sqlite_master WHERE type='table' AND name IN("
                              "'source_prefs','version_choice','copy_choice','store_migration')");
        while (tables.row())
        {
            ++result.tables;
            const auto name = tables.string(0);
            if (name == "copy_choice")
                result.copy_shape = table_shape(name) == kCopyChoiceShape;
            else if (name == "store_migration")
                result.migration_shape = table_shape(name) == kStoreMigrationShape;
        }
        Statement triggers(db_, "SELECT name,sql FROM sqlite_master WHERE type='trigger' AND "
                                "name IN('v2_source_changed','v2_source_removed')");
        while (triggers.row())
        {
            ++result.triggers;
            const auto name = triggers.string(0);
            const auto sql = triggers.string(1);
            result.trigger_text +=
                name == "v2_source_changed" ? sql == kChangedSql : sql == kRemovedSql;
        }
        result.read = tables.stmt != nullptr && triggers.stmt != nullptr;
        return result;
    };
    auto before = state();
    if (!before.read)
        return false;
    if (version >= 2 && before.whole())
        return true;
    if (version > 2)
    {
        diag::event("library v%d: v2 objects differ (%d of 4 tables, %d of 2 triggers); left alone",
                    version, before.tables, before.triggers);
        return true;
    }
    const std::string script =
        std::string("BEGIN IMMEDIATE;") +
        (before.copy_shape ? "" : "DROP TABLE IF EXISTS copy_choice;") +
        (before.migration_shape ? "" : "DROP TABLE IF EXISTS store_migration;") +
        "CREATE TABLE IF NOT EXISTS source_prefs (source INTEGER PRIMARY KEY "
        "REFERENCES sources(id) ON DELETE CASCADE,position INTEGER NOT NULL,enabled "
        "INTEGER NOT NULL DEFAULT 1,outcome INTEGER NOT NULL DEFAULT 0,outcome_unix "
        "INTEGER,ok_unix INTEGER);"
        // Keyed by the chosen member's item id, which never moves between groups.
        "CREATE TABLE IF NOT EXISTS version_choice (item TEXT PRIMARY KEY,kind "
        "INTEGER,source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,"
        "chosen INTEGER);"
        // The country is not in the copy hash; '' is unknown. The key is the uint64
        // hash as int64.
        "CREATE TABLE IF NOT EXISTS copy_choice (copy_key INTEGER NOT NULL,country "
        "TEXT NOT NULL DEFAULT '',source INTEGER NOT NULL REFERENCES sources(id) ON "
        "DELETE CASCADE,item TEXT NOT NULL,chosen INTEGER,PRIMARY "
        "KEY(copy_key,country));"
        // A try counter only: the migration's state lives in the store file. The
        // store's meta(source_fp), as int64, so another console's counter never
        // applies.
        "CREATE TABLE IF NOT EXISTS store_migration (source INTEGER REFERENCES "
        "sources(id) ON DELETE CASCADE,source_fp INTEGER NOT NULL,list TEXT,tries "
        "INTEGER NOT NULL DEFAULT 0,last_try INTEGER,PRIMARY "
        "KEY(source,source_fp,list));"
        "DROP TRIGGER IF EXISTS v2_source_changed;"
        "CREATE TRIGGER " V2_CHANGED_TRIGGER "DROP TRIGGER IF EXISTS v2_source_removed;"
        "CREATE TRIGGER " V2_REMOVED_TRIGGER V2_FILL_PREFS ";" +
        (version < 2 ? "PRAGMA user_version=2;" : "") + "COMMIT;";
    if (sqlite3_exec(db_, script.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK)
        (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    else if (const auto after = state(); after.whole())
    {
        if (version >= 2)
            diag::event("library v2 made again: had %d of 4 tables, %d of 2 triggers, %d current",
                        before.tables, before.triggers, before.trigger_text);
        return true;
    }
    // Without their tables the triggers would stop every edit to sources, in older builds too.
    if (const auto after = state(); after.read && after.tables < 4 && after.triggers > 0 &&
                                    sqlite3_exec(db_,
                                                 "DROP TRIGGER IF EXISTS v2_source_changed;"
                                                 "DROP TRIGGER IF EXISTS v2_source_removed;",
                                                 nullptr, nullptr, nullptr) == SQLITE_OK)
        diag::event("library v2 triggers dropped until their tables can be made");
    return false;
}

// "name type notnull default pk;" per column: enough to tell a table made by another rule.
std::string Library::table_shape(const std::string &table) const
{
    std::string shape;
    Statement query(db_, ("PRAGMA table_info(" + table + ")").c_str());
    while (query.row())
        shape += query.string(1) + ' ' + query.string(2) + ' ' + query.string(3) + ' ' +
                 (sqlite3_column_type(query.stmt, 4) == SQLITE_NULL ? "-" : query.string(4)) + ' ' +
                 query.string(5) + ';';
    return shape;
}

bool Library::fill_source_prefs()
{
    {
        Statement pending(db_, "SELECT 1 FROM sources s WHERE NOT EXISTS(SELECT 1 FROM "
                               "source_prefs p WHERE p.source=s.id) LIMIT 1");
        if (!pending.stmt)
            return false;
        if (!pending.row())
            return true;
    }
    Statement fill(db_, V2_FILL_PREFS);
    return fill.done();
}

std::vector<SourcePrefs> Library::source_prefs() const
{
    std::vector<SourcePrefs> result;
    (void)read_source_prefs(&result);
    return result;
}
bool Library::read_source_prefs(std::vector<SourcePrefs> *out) const
{
    std::vector<SourcePrefs> result;
    Statement query(db_, "SELECT source,position,enabled,outcome,IFNULL(outcome_unix,0),"
                         "IFNULL(ok_unix,0) FROM source_prefs ORDER BY position,source");
    while (query.row())
    {
        SourcePrefs prefs;
        prefs.source = sqlite3_column_int64(query.stmt, 0);
        prefs.position = sqlite3_column_int64(query.stmt, 1);
        prefs.enabled = sqlite3_column_int(query.stmt, 2) != 0;
        const int outcome = sqlite3_column_int(query.stmt, 3);
        prefs.outcome = outcome >= 0 && outcome <= static_cast<int>(SourceOutcome::offline)
                            ? static_cast<SourceOutcome>(outcome)
                            : SourceOutcome::none;
        prefs.outcome_unix = std::max<std::int64_t>(0, sqlite3_column_int64(query.stmt, 4));
        prefs.ok_unix = std::max<std::int64_t>(0, sqlite3_column_int64(query.stmt, 5));
        result.push_back(prefs);
    }
    if (!query.finished())
        return false;
    *out = std::move(result);
    return true;
}

bool Library::set_source_order(const std::vector<std::int64_t> &ids)
{
    if (db_ == nullptr ||
        sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    bool ok = true;
    std::int64_t position = 0;
    for (const auto id : ids)
    {
        Statement move(db_, "UPDATE source_prefs SET position=?2 WHERE source=?1 AND "
                            "position<>?2");
        ok = ok && move.integer(1, id) && move.integer(2, position++) && move.done();
    }
    // The rest keep their order, after the rows named.
    std::vector<std::int64_t> rest;
    if (ok)
    {
        Statement query(db_, "SELECT source FROM source_prefs ORDER BY position,source");
        ok = query.stmt != nullptr;
        while (ok && query.row())
            if (const auto id = sqlite3_column_int64(query.stmt, 0);
                std::find(ids.begin(), ids.end(), id) == ids.end())
                rest.push_back(id);
    }
    for (const auto id : rest)
    {
        Statement move(db_, "UPDATE source_prefs SET position=?2 WHERE source=?1 AND "
                            "position<>?2");
        ok = ok && move.integer(1, id) && move.integer(2, position++) && move.done();
    }
    if (ok && sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK)
        return true;
    (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

bool Library::set_source_enabled(std::int64_t id, bool enabled)
{
    Statement query(db_, "UPDATE source_prefs SET enabled=?2 WHERE source=?1");
    return query.integer(1, id) && query.integer(2, enabled ? 1 : 0) && query.done() &&
           sqlite3_changes(db_) == 1;
}

bool Library::save_source_outcome(std::int64_t id, SourceOutcome outcome, std::int64_t when)
{
    if (when <= 0)
        return false;
    Statement query(db_, "UPDATE source_prefs SET outcome=?2,outcome_unix=?3,ok_unix=CASE WHEN "
                         "?2=1 THEN ?3 ELSE ok_unix END WHERE source=?1");
    return query.integer(1, id) && query.integer(2, static_cast<int>(outcome)) &&
           query.integer(3, when) && query.done() && sqlite3_changes(db_) == 1;
}

std::optional<CopyChoice> Library::copy_choice(std::uint64_t copy_key,
                                               std::string_view country) const
{
    Statement query(db_, "SELECT source,item,IFNULL(chosen,0) FROM copy_choice WHERE copy_key=?1 "
                         "AND country=?2");
    // Key 0 is a lone row (a divider or header): it never joins a group.
    const auto key = copy_key == 0 ? std::nullopt : country_key(country);
    if (!key || !query.integer(1, stored_key(copy_key)) || !query.text(2, *key) || !query.row())
        return std::nullopt;
    CopyChoice choice;
    choice.source = sqlite3_column_int64(query.stmt, 0);
    choice.item = query.string(1);
    choice.chosen = sqlite3_column_int64(query.stmt, 2);
    return choice;
}

bool Library::save_copy_choice(std::uint64_t copy_key, std::string_view country,
                               const CopyChoice &choice)
{
    const auto key = copy_key == 0 ? std::nullopt : country_key(country);
    if (!key || choice.source <= 0 || !valid_text(choice.item, 1024))
        return false;
    Statement query(db_, "INSERT INTO copy_choice VALUES(?1,?2,?3,?4,?5) ON CONFLICT(copy_key,"
                         "country) DO UPDATE SET source=excluded.source,item=excluded.item,"
                         "chosen=excluded.chosen");
    return query.integer(1, stored_key(copy_key)) && query.text(2, *key) &&
           query.integer(3, choice.source) && query.text(4, choice.item) &&
           query.integer(5, choice.chosen) && query.done();
}

int Library::store_migration_tries(std::int64_t source, std::uint64_t source_fp,
                                   std::string_view list) const
{
    Statement query(db_, "SELECT tries FROM store_migration WHERE source=?1 AND source_fp=?2 AND "
                         "list=?3");
    if (!valid_text(list, 1024) || !query.integer(1, source) ||
        !query.integer(2, stored_key(source_fp)) || !query.text(3, list) || !query.row())
        return 0;
    return std::max(0, sqlite3_column_int(query.stmt, 0));
}

bool Library::count_store_migration_try(std::int64_t source, std::uint64_t source_fp,
                                        std::string_view list, std::int64_t when)
{
    if (source <= 0 || !source_fp || !valid_text(list, 1024))
        return false;
    Statement query(db_, "INSERT INTO store_migration VALUES(?1,?2,?3,1,?4) ON CONFLICT(source,"
                         "source_fp,list) DO UPDATE SET tries=tries+1,last_try=excluded.last_try");
    return query.integer(1, source) && query.integer(2, stored_key(source_fp)) &&
           query.text(3, list) && query.integer(4, when) && query.done();
}

// Seeds missing identities and settles stale ones; writes only when one needs it.
bool Library::reconcile_identities()
{
    {
        Statement pending(db_, "SELECT 1 FROM sources s LEFT JOIN source_identity i ON "
                               "i.source=s.id WHERE i.source IS NULL OR i.stale<>0 LIMIT 1");
        if (!pending.stmt)
            return false;
        if (!pending.row())
            return true;
    }
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    if (reconcile_identity_rows(db_) &&
        sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK)
        return true;
    (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

std::map<std::string, std::string, std::less<>> Library::channel_names(std::uint64_t source) const
{
    std::map<std::string, std::string, std::less<>> result;
    Statement query(db_, "SELECT channel,name FROM channel_names WHERE source=?1");
    if (query.text(1, std::to_string(source)))
        while (query.row())
        {
            auto id = query.string(0);
            auto name = query.string(1);
            if (valid_text(id, 256) && valid_text(name, 256))
                result.emplace(std::move(id), std::move(name));
        }
    return result;
}

bool Library::rename_channel(std::uint64_t source, std::string_view channel, std::string_view name)
{
    if (!valid_text(channel, 256) || (!name.empty() && !valid_text(name, 256)))
        return false;
    Statement query(db_, name.empty()
                             ? "DELETE FROM channel_names WHERE source=?1 AND channel=?2"
                             : "INSERT INTO channel_names VALUES(?1,?2,?3) ON "
                               "CONFLICT(source,channel) DO UPDATE SET name=excluded.name");
    return query.text(1, std::to_string(source)) && query.text(2, channel) &&
           (name.empty() || query.text(3, name)) && query.done();
}

std::unordered_set<std::string> Library::hidden_channels(std::uint64_t source) const
{
    std::unordered_set<std::string> result;
    Statement query(db_, "SELECT channel FROM hidden_channels WHERE source=?1");
    if (query.text(1, std::to_string(source)))
        while (query.row())
        {
            auto id = query.string(0);
            if (valid_text(id, 256))
                result.insert(std::move(id));
        }
    return result;
}

bool Library::hide_channel(std::uint64_t source, std::string_view channel, bool hidden)
{
    if (!valid_text(channel, 256))
        return false;
    Statement query(db_, hidden ? "INSERT OR IGNORE INTO hidden_channels VALUES(?1,?2)"
                                : "DELETE FROM hidden_channels WHERE source=?1 AND channel=?2");
    return query.text(1, std::to_string(source)) && query.text(2, channel) && query.done();
}

std::vector<std::string> Library::channel_order(std::uint64_t source, bool favorites) const
{
    std::vector<std::string> result;
    Statement query(db_, "SELECT channel FROM channel_order WHERE source=?1 AND favorites=?2 ORDER "
                         "BY position,channel");
    if (query.text(1, std::to_string(source)) && query.integer(2, favorites))
        while (query.row())
            result.push_back(query.string(0));
    return result;
}

bool Library::save_channel_order(std::uint64_t source, bool favorites,
                                 const std::vector<std::string> &ids)
{
    if (!db_ || ids.size() > 250000 ||
        std::any_of(ids.begin(), ids.end(), [](const auto &id) { return !valid_text(id, 256); }) ||
        sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    const auto key = std::to_string(source);
    Statement clear(db_, "DELETE FROM channel_order WHERE source=?1 AND favorites=?2");
    bool ok = clear.text(1, key) && clear.integer(2, favorites) && clear.done();
    Statement row(db_, "INSERT INTO channel_order VALUES(?1,?2,?3,?4)");
    for (std::size_t i = 0; ok && i < ids.size(); ++i)
    {
        ok = row.text(1, key) && row.integer(2, favorites) && row.text(3, ids[i]) &&
             row.integer(4, static_cast<std::int64_t>(i)) && row.done();
        if (row.stmt)
            sqlite3_reset(row.stmt);
    }
    if (ok && sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK)
        return true;
    sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

std::vector<SavedSource> Library::sources() const
{
    std::vector<SavedSource> result;
    (void)read_sources(&result);
    return result;
}
bool Library::read_sources(std::vector<SavedSource> *out) const
{
    std::vector<SavedSource> result;
    // Source order; by id, as before, when the v2 tables are missing.
    Statement ordered(db_, "SELECT s.id,s.kind,s.name,s.url,s.username,s.password,s.mac,"
                           "s.schedule FROM sources s LEFT JOIN source_prefs p ON p.source=s.id "
                           "ORDER BY p.position IS NULL,p.position,s.id");
    Statement by_id(ordered.stmt ? nullptr : db_,
                    "SELECT id,kind,name,url,username,password,mac,schedule FROM sources ORDER "
                    "BY id");
    auto &query = ordered.stmt ? ordered : by_id;
    while (query.row())
    {
        SavedSource source{sqlite3_column_int64(query.stmt, 0),
                           sqlite3_column_int(query.stmt, 1),
                           query.string(2),
                           query.string(3),
                           query.string(4),
                           query.string(5),
                           query.string(6),
                           static_cast<RefreshSchedule>(sqlite3_column_int(query.stmt, 7))};
        Statement extra(db_, "SELECT headers FROM source_extra_headers WHERE source=?1");
        if (extra.integer(1, source.id) && extra.row())
            source.extra_headers = extra.string(0);
        Statement http(db_, "SELECT user_agent,referrer FROM source_http WHERE source=?1");
        if (http.integer(1, source.id) && http.row())
        {
            source.user_agent = http.string(0);
            source.referrer = http.string(1);
        }
        if (valid_source(source))
        {
            if (source.kind == 2)
            {
                Statement info(
                    db_, "SELECT expires,connections,checked FROM account_info WHERE source=?1");
                if (info.integer(1, source.id) && info.row())
                    source.account = {sqlite3_column_int64(info.stmt, 0),
                                      sqlite3_column_int64(info.stmt, 1),
                                      sqlite3_column_int64(info.stmt, 2)};
            }
            source.hosts = load_hosts(db_, source.id);
            source.fingerprint = load_fingerprint(db_, source);
            result.push_back(std::move(source));
        }
    }
    if (!query.finished())
        return false;
    *out = std::move(result);
    return true;
}

std::pair<int, int> Library::guide_timing(std::int64_t source) const
{
    Statement query(db_, "SELECT guide_minutes,catchup_minutes FROM guide_timing WHERE source=?1");
    if (!query.integer(1, source) || !query.row())
        return {};
    const auto guide = sqlite3_column_int(query.stmt, 0),
               catchup = sqlite3_column_int(query.stmt, 1);
    if (guide < -720 || guide > 720 || catchup < -720 || catchup > 720)
        return {};
    return {guide, catchup};
}
bool Library::set_guide_timing(std::int64_t source, int guide_minutes, int catchup_minutes)
{
    if (source <= 0 || guide_minutes < -720 || guide_minutes > 720 || catchup_minutes < -720 ||
        catchup_minutes > 720)
        return false;
    Statement query(
        db_, "INSERT INTO guide_timing VALUES(?1,?2,?3) ON CONFLICT(source) DO UPDATE SET "
             "guide_minutes=excluded.guide_minutes,catchup_minutes=excluded.catchup_minutes");
    return query.integer(1, source) && query.integer(2, guide_minutes) &&
           query.integer(3, catchup_minutes) && query.done();
}

bool Library::save_account_info(std::int64_t source, const AccountInfo &info)
{
    if (info.expires_unix < -1 || info.expires_unix > INT64_C(253402300799) ||
        info.max_connections < -1 || info.max_connections > 1000000 || info.checked_unix <= 0)
        return false;
    Statement query(
        db_, "INSERT INTO account_info SELECT id,?2,?3,?4 FROM sources WHERE id=?1 AND kind=2 "
             "ON CONFLICT(source) DO UPDATE SET expires=excluded.expires,"
             "connections=excluded.connections,checked=excluded.checked");
    return query.integer(1, source) && query.integer(2, info.expires_unix) &&
           query.integer(3, info.max_connections) && query.integer(4, info.checked_unix) &&
           query.done() && sqlite3_changes(db_) == 1;
}

bool Library::save_source(SavedSource *source, std::uint64_t adopt_fingerprint,
                          std::int64_t *duplicate_of)
{
    if (duplicate_of != nullptr)
        *duplicate_of = 0;
    if (source == nullptr || !valid_source(*source, true))
        return false;
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    const auto id = source->id ? source->id : next_source_id(db_);
    std::optional<SavedSource> stored;
    {
        Statement query(db_, "SELECT id,kind,url,username,password,mac FROM sources WHERE id=?1");
        if (query.integer(1, id) && query.row())
            stored = stored_row(query, 0);
    }
    // The candidate never takes hosts or fingerprint from the caller's copy.
    SavedSource row = *source;
    row.id = id;
    row.hosts.clear();
    row.fingerprint = 0;
    if (!row.url.empty())
    {
        if (stored && !stored->url.empty() && same_address(row.kind, row.url, stored->url))
            row.url = stored->url; // keeps a seeded legacy address byte for byte
        else
        {
            auto canonical = row;
            canonical.url = canonical_address(row.kind, row.url);
            if (valid_source(canonical, true))
                row.url = std::move(canonical.url);
        }
    }
    const bool account_changed =
        !stored || stored->kind != row.kind || stored->username != row.username ||
        stored->password != row.password || stored->mac != row.mac || stored->url != row.url;
    if (account_changed && row.kind != 0 && !row.url.empty())
        if (const auto other = find_duplicate(db_, id, row, stored ? 0 : adopt_fingerprint))
        {
            (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            if (duplicate_of != nullptr)
                *duplicate_of = other;
            return false;
        }
    std::string name = row.name;
    if (name.empty())
    {
        constexpr const char *original[] = {"No source", "Custom playlist", "Xtream Codes account",
                                            "MAC-code portal"};
        constexpr const char *prefix[] = {
            "", "Playlist", "Xtream account", "MAC-code portal", "HDHomeRun", "Tvheadend"};
        // The original slots keep their own names; others are numbered by ID.
        name = id >= 1 && id <= 4 && row.kind == id - 1
                   ? std::string(original[id - 1])
                   : std::string(prefix[row.kind]) + " #" + std::to_string(id);
    }
    Statement query(
        db_,
        "INSERT INTO sources VALUES(?1,?2,?3,?4,?5,?6,?7,?8)"
        " ON CONFLICT(id) DO UPDATE SET kind=excluded.kind,name=excluded.name,url=excluded.url,"
        "username=excluded.username,password=excluded.password,mac=excluded.mac,schedule=excluded."
        "schedule");
    bool saved = id != 0 && query.integer(1, id) && query.integer(2, row.kind) &&
                 query.text(3, name) && query.text(4, row.url) && query.text(5, row.username) &&
                 query.text(6, row.password) && query.text(7, row.mac) &&
                 query.integer(8, static_cast<int>(row.schedule)) && query.done();
    Statement http(db_, "INSERT INTO source_http VALUES(?1,?2,?3) ON CONFLICT(source) "
                        "DO UPDATE SET user_agent=excluded.user_agent,referrer=excluded.referrer");
    saved = saved && http.integer(1, id) && http.text(2, row.user_agent) &&
            http.text(3, row.referrer) && http.done();
    Statement extra(db_, "INSERT INTO source_extra_headers VALUES(?1,?2) ON CONFLICT(source) "
                         "DO UPDATE SET headers=excluded.headers");
    saved = saved && extra.integer(1, id) && extra.text(2, row.extra_headers) && extra.done();
    saved =
        saved && reconcile_hosts(db_, id, row.kind, stored ? stored->url : std::string(), row.url);
    if (saved && !stored)
    {
        // A new row: today's fingerprint, or the one an import brings.
        Statement seed(db_, "INSERT OR REPLACE INTO source_identity VALUES(?1,?2,0)");
        saved = seed.integer(1, id) &&
                seed.text(2, fingerprint_text(adopt_fingerprint ? adopt_fingerprint
                                                                : legacy_fingerprint(row))) &&
                seed.done();
    }
    saved = saved && reconcile_identity_rows(db_);
    if (saved && row.kind == 2 && !row.url.empty())
    {
        // Defensive: sources.url must stay the first enabled address (fires no trigger on kind 2).
        const auto primary = first_enabled_host(db_, id);
        Statement fix(db_, "UPDATE sources SET url=?2 WHERE id=?1 AND url<>?2");
        saved = !primary.empty() && fix.integer(1, id) && fix.text(2, primary) && fix.done();
        row.url = primary;
        if (saved && stored && stored->url != primary)
            saved = lock_for_older_builds(db_, id);
    }
    if (saved && sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK)
    {
        if (!stored)
            (void)fill_source_prefs(); // its own write: the row is saved even without v2
        source->id = id;
        source->name = std::move(name);
        source->url = std::move(row.url);
        source->hosts = load_hosts(db_, id);
        source->fingerprint = load_fingerprint(db_, *source);
        return true;
    }
    (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

bool Library::save_hosts(std::int64_t id, const std::vector<SourceHost> &hosts)
{
    if (db_ == nullptr || hosts.size() > 64)
        return false;
    // Canonical, unique, at most 16 live and the newest 8 removed addresses.
    std::vector<SourceHost> wanted;
    std::size_t live = 0, enabled = 0, removed = 0;
    for (const auto &host : hosts)
        removed += (host.flags & kHostRemoved) != 0;
    for (const auto &input : hosts)
    {
        SourceHost host = input;
        host.flags &= kHostCredentialsChanged | kHostRemoved;
        host.url = canonical_address(2, host.url);
        if (!iptv::ValidateXtreamCredentials({host.url, "user", "pass"}) || host.url.size() > 4096)
            return false;
        if (std::any_of(wanted.begin(), wanted.end(), [&](const SourceHost &other)
                        { return same_address(2, other.url, host.url); }))
            continue;
        if (host.flags & kHostRemoved)
        {
            if (removed-- > 8)
                continue;
            host.enabled = false;
        }
        else
        {
            ++live;
            enabled += host.enabled;
        }
        wanted.push_back(std::move(host));
    }
    if (live > 16 || enabled == 0)
        return false;
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    bool ok = false;
    std::string previous;
    {
        Statement kind(db_, "SELECT kind,url FROM sources WHERE id=?1");
        ok = kind.integer(1, id) && kind.row() && sqlite3_column_int(kind.stmt, 0) == 2;
        if (ok)
            previous = kind.string(1);
    }
    // Unchanged addresses keep their stored bytes and health.
    const auto stored = ok ? load_hosts(db_, id) : std::vector<SourceHost>{};
    for (auto &host : wanted)
        for (const auto &old : stored)
            if (same_address(2, old.url, host.url))
            {
                host.url = old.url;
                host.health = old.health;
                host.last_ok = old.last_ok;
                host.last_fail = old.last_fail;
                host.last_error = old.last_error;
                host.failures = old.failures;
                break;
            }
    Statement clear(db_, "DELETE FROM source_hosts WHERE source=?1");
    ok = ok && clear.integer(1, id) && clear.done();
    for (std::size_t i = 0; ok && i < wanted.size(); ++i)
    {
        const auto &host = wanted[i];
        Statement put(db_, "INSERT INTO source_hosts VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)");
        ok = put.integer(1, id) && put.text(2, host.url) &&
             put.integer(3, static_cast<std::int64_t>(i)) && put.integer(4, host.enabled) &&
             put.integer(5, host.flags) &&
             put.integer(6, std::clamp(static_cast<int>(host.health), 0, 2)) &&
             put.integer(7, host.last_ok) && put.integer(8, host.last_fail) &&
             put.text(9, host.last_error.substr(0, 256)) && put.integer(10, host.failures) &&
             put.done();
    }
    // An address change on kind 2 fires no data trigger.
    const auto primary = ok ? first_enabled_host(db_, id) : std::string();
    Statement url(db_, "UPDATE sources SET url=?2 WHERE id=?1 AND url<>?2");
    ok = ok && !primary.empty() && url.integer(1, id) && url.text(2, primary) && url.done();
    if (ok && primary != previous)
        ok = lock_for_older_builds(db_, id);
    if (ok && sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK)
        return true;
    (void)sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

bool Library::save_host_health(std::int64_t id, const SourceHost &host)
{
    if (db_ == nullptr)
        return false;
    Statement query(db_, "UPDATE source_hosts SET health=?3,last_ok=?4,last_fail=?5,last_error=?6,"
                         "failures=?7 WHERE source=?1 AND url=?2");
    return query.integer(1, id) && query.text(2, host.url) &&
           query.integer(3, std::clamp(static_cast<int>(host.health), 0, 2)) &&
           query.integer(4, host.last_ok) && query.integer(5, host.last_fail) &&
           query.text(6, host.last_error.substr(0, 256)) && query.integer(7, host.failures) &&
           query.done() && sqlite3_changes(db_) == 1;
}

bool Library::remove_source(std::int64_t id)
{
    if (id <= 4)
        return false;
    Statement query(db_, "DELETE FROM sources WHERE id=?1");
    return query.integer(1, id) && query.done();
}

std::int64_t Library::selected_source() const
{
    Statement query(db_, "SELECT source FROM selection WHERE singleton=1");
    return query.row() ? sqlite3_column_int64(query.stmt, 0) : 0;
}

std::pair<std::uint64_t, std::uint64_t> Library::playback_progress(std::string_view channel) const
{
    Statement query(db_, "SELECT position,duration FROM playback_progress WHERE channel=?1");
    if (!valid_text(channel, 1024) || !query.text(1, channel) || !query.row())
        return {};
    const auto position = sqlite3_column_int64(query.stmt, 0);
    const auto duration = sqlite3_column_int64(query.stmt, 1);
    if (position < 0 || duration < 0 || position > INT64_MAX / 4 || duration > INT64_MAX / 4 ||
        (duration && position >= duration))
        return {};
    return {static_cast<std::uint64_t>(position), static_cast<std::uint64_t>(duration)};
}

bool Library::save_playback_progress(std::string_view channel, std::uint64_t position_us,
                                     std::uint64_t duration_us)
{
    if (!valid_text(channel, 1024) || position_us > INT64_MAX / 4 || duration_us > INT64_MAX / 4 ||
        (duration_us && position_us >= duration_us))
        return false;
    if (!position_us)
    {
        Statement query(db_, "DELETE FROM playback_progress WHERE channel=?1");
        return query.text(1, channel) && query.done();
    }
    Statement query(db_, "INSERT INTO playback_progress VALUES(?1,?2,?3) ON CONFLICT(channel)"
                         " DO UPDATE SET position=excluded.position,duration=excluded.duration");
    return query.text(1, channel) && query.integer(2, position_us) &&
           query.integer(3, duration_us) && query.done();
}

std::optional<VodTrack> Library::vod_track(std::int64_t source, std::uint64_t fingerprint,
                                           std::string_view id, VodTrackKind kind) const
{
    Statement query(db_, "SELECT language,title,flags,number FROM series_tracks "
                         "WHERE source=?1 AND fingerprint=?2 AND series=?3 AND kind=?4");
    if (!valid_track_key(id, kind) || !query.integer(1, source) ||
        !query.text(2, std::to_string(fingerprint)) || !query.text(3, id) ||
        !query.integer(4, static_cast<int>(kind)) || !query.row())
        return std::nullopt;
    return VodTrack{query.string(0), query.string(1),
                    static_cast<unsigned>(sqlite3_column_int(query.stmt, 2)),
                    static_cast<unsigned>(sqlite3_column_int(query.stmt, 3))};
}

bool Library::save_vod_track(std::int64_t source, std::uint64_t fingerprint, std::string_view id,
                             VodTrackKind kind, const VodTrack &track)
{
    if (source <= 0 || !fingerprint || !valid_track_key(id, kind) ||
        (!track.language.empty() && !valid_text(track.language, 32)) ||
        (!track.title.empty() && !valid_text(track.title, 128)))
        return false;
    Statement put(db_, "INSERT OR REPLACE INTO series_tracks "
                       "(source,fingerprint,series,kind,language,title,flags,number) "
                       "VALUES(?1,?2,?3,?4,?5,?6,?7,?8)");
    return put.integer(1, source) && put.text(2, std::to_string(fingerprint)) && put.text(3, id) &&
           put.integer(4, static_cast<int>(kind)) && put.text(5, track.language) &&
           put.text(6, track.title) && put.integer(7, track.flags) &&
           put.integer(8, track.number) && put.done();
}

bool Library::forget_vod_track(std::int64_t source, std::uint64_t fingerprint, std::string_view id,
                               VodTrackKind kind)
{
    Statement query(db_, "DELETE FROM series_tracks "
                         "WHERE source=?1 AND fingerprint=?2 AND series=?3 AND kind=?4");
    return valid_track_key(id, kind) && query.integer(1, source) &&
           query.text(2, std::to_string(fingerprint)) && query.text(3, id) &&
           query.integer(4, static_cast<int>(kind)) && query.done();
}

bool Library::remember_vod(std::int64_t source, std::uint64_t fingerprint,
                           const iptv::ChannelView &channel, std::string_view series,
                           std::int64_t updated)
{
    if (source <= 0 || !fingerprint || updated < 0 || !valid_resume(channel, series))
        return false;
    if (sqlite3_exec(db_, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    Statement put(db_, "INSERT OR REPLACE INTO resume_items VALUES("
                       "?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20)");
    bool ok = put.text(1, channel.id) && put.integer(2, source) &&
              put.text(3, std::to_string(fingerprint)) && put.integer(4, updated) &&
              put.text(5, channel.name) && put.text(6, channel.url) &&
              put.text(7, channel.tvg_logo) && put.text(8, channel.group_title) &&
              put.integer(9, channel.adult) && put.text(10, series) &&
              put.text(11, channel.http_user_agent) && put.text(12, channel.http_referrer) &&
              put.text(13, channel.tvg_id);
    for (unsigned i = 0; i < 3; ++i)
        ok = ok && put.text(14 + i, i < channel.alternate_urls.size() ? channel.alternate_urls[i]
                                                                      : std::string_view());
    for (unsigned i = 0; i < 4; ++i)
        ok = ok && put.text(17 + i, i < channel.alternate_group_titles.size()
                                        ? channel.alternate_group_titles[i]
                                        : std::string_view());
    ok = ok && put.done();
    // Keep at most fifty snapshots per local profile.
    ok = ok && sqlite3_exec(
                   db_,
                   "DELETE FROM resume_items WHERE channel NOT IN "
                   "(SELECT channel FROM resume_items ORDER BY updated DESC,rowid DESC LIMIT 50)",
                   nullptr, nullptr, nullptr) == SQLITE_OK;
    if (ok && sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK)
        return true;
    sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}
std::vector<ResumeItem> Library::unfinished_vod(std::int64_t source,
                                                std::uint64_t fingerprint) const
{
    std::vector<ResumeItem> result;
    Statement query(db_,
                    "SELECT r.*,p.position,p.duration FROM resume_items r "
                    "JOIN playback_progress p ON p.channel=r.channel WHERE r.source=?1 AND "
                    "r.fingerprint=?2 AND p.position>0 AND (p.duration=0 OR p.position<p.duration) "
                    "ORDER BY r.updated DESC,r.rowid DESC LIMIT 50");
    if (!query.integer(1, source) || !query.text(2, std::to_string(fingerprint)))
        return result;
    while (query.row())
        if (auto item = read_resume(query, fingerprint))
            result.push_back(std::move(*item));
    return result;
}

std::optional<ResumeItem> Library::last_series_episode(std::int64_t source,
                                                       std::uint64_t fingerprint,
                                                       std::string_view series) const
{
    // A finished episode keeps its row and loses its position, so the position
    // is left-joined: 0 means "from the start".
    Statement query(db_, "SELECT r.*,IFNULL(p.position,0),IFNULL(p.duration,0) FROM resume_items r "
                         "LEFT JOIN playback_progress p ON p.channel=r.channel WHERE r.source=?1 "
                         "AND r.fingerprint=?2 AND r.series=?3 ORDER BY r.updated DESC,r.rowid "
                         "DESC LIMIT 1");
    if (series.empty() || !query.integer(1, source) ||
        !query.text(2, std::to_string(fingerprint)) || !query.text(3, series) || !query.row())
        return std::nullopt;
    return read_resume(query, fingerprint);
}

bool Library::select_source(std::int64_t id)
{
    Statement query(db_, "INSERT INTO selection VALUES(1,?1) ON CONFLICT(singleton) DO UPDATE SET "
                         "source=excluded.source");
    return query.integer(1, id) && query.done();
}

bool Library::remember_channel(std::int64_t source, std::string_view channel)
{
    if (!valid_text(channel, 256))
        return false;
    Statement query(db_, "INSERT INTO last_channel VALUES(1,?1,?2) ON CONFLICT(singleton)"
                         " DO UPDATE SET source=excluded.source,channel=excluded.channel");
    return query.integer(1, source) && query.text(2, channel) && query.done();
}

std::pair<std::int64_t, std::string> Library::last_channel() const
{
    Statement query(db_, "SELECT source,channel FROM last_channel WHERE singleton=1");
    if (!query.row())
        return {};
    return {sqlite3_column_int64(query.stmt, 0), query.string(1)};
}

std::unordered_set<std::string> Library::hidden_categories(std::uint64_t source) const
{
    std::unordered_set<std::string> result;
    (void)read_hidden_categories(source, &result);
    return result;
}
bool Library::read_hidden_categories(std::uint64_t source,
                                     std::unordered_set<std::string> *out) const
{
    std::unordered_set<std::string> result;
    Statement query(db_, "SELECT category FROM hidden_categories WHERE source=?1");
    if (!query.text(1, std::to_string(source)))
        return false;
    while (query.row())
        result.insert(query.string(0));
    if (!query.finished())
        return false;
    *out = std::move(result);
    return true;
}

bool Library::hide_category(std::uint64_t source, std::string_view category, bool hidden)
{
    if (!valid_text(category, iptv::kDefaultMaxFieldBytes))
        return false;
    Statement query(db_, hidden ? "INSERT OR IGNORE INTO hidden_categories VALUES(?1,?2)"
                                : "DELETE FROM hidden_categories WHERE source=?1 AND category=?2");
    return query.text(1, std::to_string(source)) && query.text(2, category) && query.done();
}

std::vector<std::string> Library::folders() const
{
    std::vector<std::string> result;
    Statement query(db_, "SELECT name FROM folders ORDER BY name COLLATE NOCASE,name");
    while (query.row())
        result.push_back(query.string(0));
    return result;
}

std::map<std::string, int> Library::category_rules(std::uint64_t source) const
{
    std::map<std::string, int> result;
    (void)read_category_rules(source, &result);
    return result;
}
bool Library::read_category_rules(std::uint64_t source, std::map<std::string, int> *out) const
{
    std::map<std::string, int> result;
    Statement query(db_, "SELECT category,rule FROM category_rules WHERE source=?1");
    if (!query.text(1, std::to_string(source)))
        return false;
    while (query.row())
        result.emplace(query.string(0), sqlite3_column_int(query.stmt, 1));
    if (!query.finished())
        return false;
    *out = std::move(result);
    return true;
}

bool Library::set_category_rule(std::uint64_t source, std::string_view category, int rule)
{
    if (!valid_text(category, iptv::kDefaultMaxFieldBytes) || rule < 0 || rule > 2)
        return false;
    Statement query(db_, rule == 0 ? "DELETE FROM category_rules WHERE source=?1 AND category=?2"
                                   : "INSERT OR REPLACE INTO category_rules VALUES(?1,?2,?3)");
    return query.text(1, std::to_string(source)) && query.text(2, category) &&
           (rule == 0 || query.integer(3, rule)) && query.done();
}

bool Library::add_folder(std::string_view name)
{
    if (!valid_text(name, 128))
        return false;
    Statement query(db_, "INSERT INTO folders VALUES(?1)");
    return query.text(1, name) && query.done();
}

bool Library::rename_folder(std::string_view name, std::string_view replacement)
{
    if (!valid_text(replacement, 128))
        return false;
    Statement query(db_, "UPDATE folders SET name=?2 WHERE name=?1");
    return query.text(1, name) && query.text(2, replacement) && query.done() &&
           sqlite3_changes(db_) == 1;
}

bool Library::remove_folder(std::string_view name)
{
    Statement query(db_, "DELETE FROM folders WHERE name=?1");
    return query.text(1, name) && query.done();
}

std::unordered_set<std::string> Library::folder_channels(std::string_view folder) const
{
    std::unordered_set<std::string> result;
    Statement query(db_, "SELECT channel FROM folder_channels WHERE folder=?1");
    if (query.text(1, folder))
        while (query.row())
            result.insert(query.string(0));
    return result;
}

bool Library::put_in_folder(std::string_view folder, std::string_view channel, bool included)
{
    if (!valid_text(channel, 256))
        return false;
    Statement query(db_, included ? "INSERT OR IGNORE INTO folder_channels VALUES(?1,?2)"
                                  : "DELETE FROM folder_channels WHERE folder=?1 AND channel=?2");
    return query.text(1, folder) && query.text(2, channel) && query.done();
}

bool Library::remove_from_folders(std::string_view channel)
{
    Statement query(db_, "DELETE FROM folder_channels WHERE channel=?1");
    return query.text(1, channel) && query.done();
}
} // namespace ptv

namespace ptv
{
std::string Library::guide_url(std::int64_t source) const
{
    Statement query(db_, "SELECT url FROM source_guide WHERE source=?1 AND length(url)<=4096");
    return query.integer(1, source) && query.row() ? query.string(0) : std::string();
}
std::map<std::string, std::string> Library::guide_mapping(std::int64_t source) const
{
    std::map<std::string, std::string> result;
    Statement query(
        db_, "SELECT channel,guide_id FROM guide_mapping WHERE source=?1 "
             "AND length(channel)<=256 AND length(guide_id)<=256 ORDER BY channel LIMIT 4096");
    if (query.integer(1, source))
        while (query.row())
            result.emplace(query.string(0), query.string(1));
    return result;
}
bool Library::set_guide_url(std::int64_t source, std::string_view url)
{
    std::string canonical;
    if (!url.empty() && (url.size() > 4096 || !iptv::CanonicalizeStreamUrl(url, &canonical)))
        return false;
    Statement change(db_, "INSERT INTO source_guide(source,url) VALUES(?1,?2) "
                          "ON CONFLICT(source) DO UPDATE SET url=excluded.url");
    return change.integer(1, source) &&
           change.text(2, url.empty() ? std::string_view("") : canonical) && change.done();
}
bool Library::set_guide_mapping(std::int64_t source, std::string_view channel,
                                std::string_view guide_id)
{
    if (!valid_text(channel, 256) || (!guide_id.empty() && !valid_text(guide_id, 256)))
        return false;
    if (guide_id.empty())
    {
        Statement erase(db_, "DELETE FROM guide_mapping WHERE source=?1 AND channel=?2");
        return erase.integer(1, source) && erase.text(2, channel) && erase.done();
    }
    Statement change(db_, "INSERT INTO guide_mapping(source,channel,guide_id) SELECT ?1,?2,?3 "
                          "WHERE (SELECT count(*) FROM guide_mapping WHERE source=?1)<4096 OR "
                          "EXISTS(SELECT 1 FROM guide_mapping WHERE source=?1 AND channel=?2) "
                          "ON CONFLICT(source,channel) DO UPDATE SET guide_id=excluded.guide_id");
    return change.integer(1, source) && change.text(2, channel) && change.text(3, guide_id) &&
           change.done() && sqlite3_changes(db_) != 0;
}
} // namespace ptv
