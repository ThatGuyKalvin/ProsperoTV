// ProsperoTV - Xtream on-demand catalogues and per-series episode lists.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/vod.hpp"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/catalog_index.hpp"
#include "tv/channel_text.hpp"
#include "iptv_json.h"
#include "iptv_store.h"
#include "iptv_source_state.h"
#include <algorithm>
#include <limits>
#include <optional>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ptv
{
namespace
{
using namespace iptv::json;
// The catalog's default; a longer list keeps its first titles and says so.
constexpr std::size_t kLimit = iptv::kDefaultMaxChannels;
constexpr std::size_t kMaxDetailBytes = 32u * 1024u * 1024u;
constexpr std::size_t kFreedInPlace = 5000; // titles: fewer are gone in no time
std::string list_key(VodKind kind, std::string_view series = {})
{
    return std::to_string(static_cast<int>(kind)) + ":" + std::string(series);
}
std::string identifier(std::uint64_t source, VodKind kind, std::string_view id)
{
    char prefix[48];
    std::snprintf(prefix, sizeof(prefix),
                  "vod:%016llx:%d:", static_cast<unsigned long long>(source),
                  static_cast<int>(kind));
    return prefix + std::string(id);
}
unsigned integer(std::string_view text)
{
    unsigned out = 0;
    const auto value = std::from_chars(text.data(), text.data() + text.size(), out);
    return value.ec == std::errc{} && value.ptr == text.data() + text.size() ? out : 0;
}
// When the provider added a title, in Unix seconds, as a number or a string of one. Anything
// else (words, a negative or far-off time, a value too long) is no date, never a failed list.
bool date_field(JsonReader *value, std::string &text)
{
    if (value->Peek() == '{' || value->Peek() == '[')
        return value->SkipValue();
    return value->OptionalStringOrScalar(&text, 24);
}
std::uint32_t added_time(std::string_view text)
{
    if (const auto dot = text.find('.');
        dot != std::string_view::npos &&
        text.find_first_not_of("0123456789", dot + 1) == std::string_view::npos)
        text = text.substr(0, dot);
    return integer(text);
}
// Through the source's addresses; the status is kept for the log.
bool fetch(const std::string &url, std::string *reply, const iptv::http::RequestControl *control,
           const iptv::http::RequestHeaders *headers, HostRoutes *routes = nullptr,
           std::int64_t row = 0, iptv::http::FetchResult *result = nullptr)
{
    constexpr std::size_t limit = 16u * 1024u * 1024u;
    auto buffer = std::make_unique<char[]>(limit + 1);
    const auto answer =
        fetch_via_hosts(routes, row, url, buffer.get(), limit + 1, limit, control, headers);
    if (result)
        *result = answer;
    if (answer.status != iptv::http::Status::ok)
        return false;
    reply->assign(buffer.get(), answer.bytes);
    return true;
}
bool detail_field(const std::string &key, JsonReader *value, VodDetails &details,
                  unsigned depth = 0)
{
    if (depth > 8)
        return false;
    if (key == "info" && value->Peek() == '{')
        return ReadObject(value, [&](const std::string &nested, JsonReader *item)
                          { return detail_field(nested, item, details, depth + 1); });
    std::string *target =
        key == "plot" || key == "description" ? &details.plot
        : key == "cast" || key == "actors"    ? &details.cast
        : key == "genre"                      ? &details.genre
        : key == "year" || key == "releaseDate" || key == "releasedate" || key == "release_date"
            ? &details.year
        : key == "rating" || key == "rating_5based" ? &details.rating
        : key == "movie_image" || key == "cover_big" || key == "cover" || key == "stream_icon"
            ? &details.poster
            : nullptr;
    if (!target)
        return value->SkipValue();
    std::string text;
    if (value->Peek() == '[')
    {
        if (!ReadArray(value,
                       [&](JsonReader *entry)
                       {
                           std::string part;
                           if (entry->Peek() == '{' || entry->Peek() == '[')
                               return entry->SkipValue();
                           if (!entry->StringOrScalar(&part, 256))
                               return false;
                           if (part != "null" && text.size() + part.size() + 2 <= 1024)
                           {
                               if (!text.empty())
                                   text += ", ";
                               text += part;
                           }
                           return true;
                       }))
            return false;
    }
    else
    {
        // Longer text than is kept is cut short, not refused: one show with a long cast list
        // must not stop the whole list loading. A poster address that long is no address.
        const std::size_t keep = target == &details.plot || target == &details.poster ? 4096
                                 : target == &details.cast                            ? 1024
                                                                                      : 256;
        if (!value->OptionalStringOrScalar(
                &text, target == &details.poster ? keep : std::numeric_limits<std::size_t>::max()))
            return false;
        if (text.size() > keep)
        {
            text.resize(keep);
            // At a whole character, and for the cast at a whole name.
            while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xc0u) == 0x80u)
                text.pop_back();
            if (!text.empty() && static_cast<unsigned char>(text.back()) >= 0xc0u)
                text.pop_back();
            if (const auto comma = text.rfind(',');
                target == &details.cast && comma != 0 && comma != std::string::npos)
                text.resize(comma);
        }
    }
    if (text == "null")
        text.clear();
    if (target == &details.year)
    {
        if (text.size() < 4 || integer(std::string_view(text).substr(0, 4)) < 1880 ||
            integer(std::string_view(text).substr(0, 4)) > 2200)
            text.clear();
        else
            text.resize(4);
    }
    if (target == &details.rating &&
        (text.size() > 16 || text.find_first_not_of("0123456789.") != std::string::npos))
        text.clear();
    if (target == &details.rating && !text.empty())
    {
        char *end = nullptr;
        const double rating = std::strtod(text.c_str(), &end);
        const bool five_based = key == "rating_5based";
        if (!end || *end != '\0' || rating < 0 || rating > (five_based ? 5 : 10))
            text.clear();
        else
        {
            if (five_based && !details.rating.empty())
                return true;
            char normalized[24];
            std::snprintf(normalized, sizeof(normalized), "%.2f", rating * (five_based ? 2 : 1));
            text = normalized;
            while (!text.empty() && text.back() == '0')
                text.pop_back();
            if (!text.empty() && text.back() == '.')
                text.pop_back();
        }
    }
    if (target == &details.poster)
    {
        std::string canonical;
        if (iptv::CanonicalizeStreamUrl(text, &canonical))
            text = std::move(canonical);
        else
            text.clear();
    }
    if (!text.empty())
        *target = std::move(text);
    return true;
}
std::string unescape(std::string_view text)
{
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        const auto digit = [](char c)
        {
            return c >= '0' && c <= '9'   ? c - '0'
                   : c >= 'a' && c <= 'f' ? c - 'a' + 10
                   : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                          : -1;
        };
        if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 &&
            digit(text[i + 2]) >= 0)
        {
            out += static_cast<char>(digit(text[i + 1]) * 16 + digit(text[i + 2]));
            i += 2;
        }
        else
            out += text[i];
    }
    return out;
}
// <server>/movie/<username>/<password>/<id>.<extension>: how an Xtream server's playlist
// names a film. The details come from the same server, with the same account.
bool xtream_movie_address(std::string_view url, iptv::XtreamCredentials *account, std::string *id)
{
    if (const auto query = url.find_first_of("?#"); query != std::string_view::npos)
        url = url.substr(0, query);
    const auto scheme = url.find("://");
    const auto movie = url.rfind("/movie/");
    if (scheme == std::string_view::npos || movie == std::string_view::npos || movie <= scheme + 3)
        return false;
    auto rest = url.substr(movie + 7);
    const auto user_end = rest.find('/');
    if (user_end == std::string_view::npos)
        return false;
    const auto password_end = rest.find('/', user_end + 1);
    if (password_end == std::string_view::npos)
        return false;
    auto file = rest.substr(password_end + 1);
    file = file.substr(0, file.find('.'));
    if (file.empty() || file.size() > 20 ||
        file.find_first_not_of("0123456789") != std::string_view::npos)
        return false;
    account->server_url = std::string(url.substr(0, movie));
    account->username = unescape(rest.substr(0, user_end));
    account->password = unescape(rest.substr(user_end + 1, password_end - user_end - 1));
    *id = std::string(file);
    return iptv::ValidateXtreamCredentials(*account);
}
void fill_missing(VodDetails &value, const VodDetails &fallback)
{
    if (value.plot.empty())
        value.plot = fallback.plot;
    if (value.cast.empty())
        value.cast = fallback.cast;
    if (value.genre.empty())
        value.genre = fallback.genre;
    if (value.year.empty())
        value.year = fallback.year;
    if (value.rating.empty())
        value.rating = fallback.rating;
    if (!fallback.poster.empty() && (value.poster.empty() || fallback.complete))
        value.poster = fallback.poster;
    value.complete = value.complete || fallback.complete;
}
std::size_t detail_bytes(const VodDetails &value)
{
    return value.plot.size() + value.cast.size() + value.genre.size() + value.year.size() +
           value.rating.size() + value.poster.size();
}
struct Parser
{
    const iptv::XtreamCredentials &account;
    VodKind kind;
    iptv::Catalog &catalog;
    std::unordered_map<std::string, iptv::XtreamCategory> categories;
    std::unordered_set<std::string> ids;
    std::size_t limit = kLimit;
    std::size_t text_bytes = 0;
    std::size_t skipped = 0; // entries the reader refused (a 25 KB title, say): left out
    bool full = false;       // the list went on past the limit: the titles so far are kept
    VodMetadata *metadata = nullptr;
    std::size_t metadata_bytes = 0;
    VodDetails series_details{};
    std::atomic<unsigned> *progress = nullptr;
    bool item(JsonReader *reader, std::string_view season = {})
    {
        std::string id, name, logo, category, extension, episode, season_number(season), adult;
        std::string added, modified;
        VodDetails details;
        if (!ReadObject(reader,
                        [&](const std::string &key, JsonReader *value)
                        {
                            if (key == (kind == VodKind::series     ? "series_id"
                                        : kind == VodKind::episodes ? "id"
                                                                    : "stream_id"))
                                return value->StringOrScalar(&id, 64);
                            if (key == "name" || key == "title")
                                return value->StringOrScalar(&name);
                            if (key == "stream_icon" || key == "cover")
                                return value->OptionalStringOrScalar(&logo,
                                                                     iptv::kDefaultMaxUrlBytes);
                            if (key == "is_adult")
                                return value->StringOrScalar(&adult, 8);
                            if (key == "category_id")
                                return value->StringOrScalar(&category, 64);
                            if (key == "container_extension")
                                return value->StringOrScalar(&extension, 12);
                            if (key == "episode_num")
                                return value->StringOrScalar(&episode, 12);
                            if (key == "season")
                                return value->StringOrScalar(&season_number, 12);
                            if (key == "added" || key == "last_modified")
                                return date_field(value, key == "added" ? added : modified);
                            return detail_field(key, value, details);
                        }))
            return false;
        if (id.empty() || id == "null" || name.empty() || name == "null")
            return true;
        if (extension == "null")
            extension.clear();
        iptv::Channel item;
        item.source_id = catalog.source_id;
        item.media_kind =
            kind == VodKind::movies ? iptv::MediaKind::movie : iptv::MediaKind::episode;
        item.id = identifier(item.source_id, kind, id);
        item.tvg_id = id;
        item.name = std::move(name);
        if (kind == VodKind::series)
        {
            if (!iptv::BuildXtreamSeriesUrl(account, id, &item.url))
                return true;
        }
        else if (!iptv::BuildXtreamMediaUrl(account, kind == VodKind::episodes, id, extension,
                                            &item.url))
            return true;
        if (!ids.insert(id).second)
            return true;
        std::string canonical;
        if (iptv::CanonicalizeStreamUrl(logo, &canonical))
            item.tvg_logo = std::move(canonical);
        const auto group = categories.find(category);
        item.group_title = group == categories.end() ? "Other" : group->second.name;
        item.adult =
            adult == "1" || adult == "true" || (group != categories.end() && group->second.adult);
        if (kind == VodKind::episodes)
        {
            const auto season_id = std::min(999u, integer(season_number));
            const auto episode_id = std::min(99999u, integer(episode));
            item.group_title = "Season " + std::to_string(season_id);
            item.source_line = season_id * 100000u + episode_id;
            if (episode_id)
                item.name = "Episode " + std::to_string(episode_id) + " · " + item.name;
        }
        else
        {
            // A show's list entry changes when episodes are added to it; a film has only `added`.
            const auto changed = kind == VodKind::series ? added_time(modified) : 0u;
            item.source_line = changed ? changed : added_time(added);
        }
        const auto bytes = item.id.size() + item.name.size() + item.url.size() +
                           item.tvg_logo.size() + item.group_title.size();
        if (full || catalog.size() >= limit || bytes > 96u * 1024u * 1024u - text_bytes)
        {
            full = true;
            return true;
        }
        text_bytes += bytes;
        fill_missing(details, series_details);
        if (details.poster.empty())
            details.poster = item.tvg_logo;
        if (metadata)
        {
            const auto size = detail_bytes(details) + item.id.size();
            if (size <= 32u * 1024u * 1024u - metadata_bytes)
            {
                metadata_bytes += size;
                metadata->emplace(item.id, std::move(details));
            }
        }
        if (!catalog.Add(item))
            return false;
        if (progress && catalog.size() % 500 == 0)
            progress->store(static_cast<unsigned>(catalog.size()), std::memory_order_relaxed);
        return true;
    }
};
} // namespace

bool load_vod(const iptv::XtreamCredentials &account, VodKind kind, std::string_view series,
              iptv::Catalog *catalog, const iptv::http::RequestControl *control, std::string *error,
              VodMetadata *metadata, const iptv::http::RequestHeaders *headers, bool *truncated,
              std::size_t limit, std::uint64_t source_id, HostRoutes *routes,
              std::int64_t source_row, std::atomic<unsigned> *progress)
{
    if (metadata)
        metadata->clear();
    if (truncated)
        *truncated = false;
    if (!catalog || !error)
        return false;
    catalog->Clear();
    error->clear();
    if (!iptv::ValidateXtreamCredentials(account))
    {
        *error = "Set up an Xtream account in Sources.";
        return false;
    }
    catalog->source_id = source_id ? source_id : iptv::XtreamSourceId(account);
    Parser parser{account, kind, *catalog, {}, {}};
    parser.metadata = metadata;
    parser.progress = progress;
    if (limit)
        parser.limit = std::min(limit, kLimit);
    std::string url, reply;
    bool ok = false;
    const auto started = platform::monotonic_us();
    iptv::http::FetchResult list_result{};
    const char *step = "the series";
    bool categories_ok = true;
    if (kind == VodKind::episodes)
    {
        if (iptv::BuildXtreamSeriesUrl(account, series, &url) &&
            fetch(url, &reply, control, headers, routes, source_row, &list_result))
        {
            JsonReader reader(reply);
            bool found = false;
            ok = ReadObject(
                     &reader,
                     [&](const std::string &key, JsonReader *value)
                     {
                         if (key == "info" && value->Peek() == '{')
                             return ReadObject(
                                 value, [&](const std::string &field, JsonReader *part)
                                 { return detail_field(field, part, parser.series_details); });
                         if (key != "episodes")
                             return value->SkipValue();
                         found = true;
                         if (value->Peek() == '[')
                         {
                             unsigned season = 0;
                             return ReadArray(value,
                                              [&](JsonReader *episode)
                                              {
                                                  const auto number = std::to_string(season++);
                                                  if (episode->Peek() == '[')
                                                      return ReadArray(
                                                          episode, [&](JsonReader *item)
                                                          { return parser.item(item, number); });
                                                  return parser.item(episode);
                                              });
                         }
                         return ReadObject(value,
                                           [&](const std::string &season, JsonReader *episodes) {
                                               return ReadArray(
                                                   episodes, [&](JsonReader *episode)
                                                   { return parser.item(episode, season); });
                                           });
                     }) &&
                 reader.Finished() && found;
        }
    }
    else
    {
        std::vector<iptv::XtreamCategory> categories;
        iptv::BuildXtreamApiUrl(
            account, kind == VodKind::movies ? "get_vod_categories" : "get_series_categories",
            &url);
        step = "the categories";
        categories_ok = fetch(url, &reply, control, headers, routes, source_row, &list_result) &&
                        iptv::ParseXtreamCategories(reply, &categories) == iptv::XtreamStatus::ok;
        if (categories_ok)
        {
            step = "the list";
            for (const auto &category : categories)
                parser.categories.emplace(category.id, category);
            iptv::BuildXtreamApiUrl(
                account, kind == VodKind::movies ? "get_vod_streams" : "get_series", &url);
            ListSplitter splitter;
            struct State
            {
                ListSplitter &splitter;
                Parser &parser;
            } state{splitter, parser};
            const iptv::http::ListSink sink{
                [](void *self, const char *bytes, std::size_t count)
                {
                    auto &s = *static_cast<State *>(self);
                    // An entry the reader refuses is left out; the list goes on.
                    return s.splitter.Feed({bytes, count},
                                           [&](std::string_view item)
                                           {
                                               JsonReader reader(item);
                                               if (!s.parser.item(&reader) || !reader.Finished())
                                                   ++s.parser.skipped;
                                               return true;
                                           });
                },
                &state};
            const auto response =
                fetch_list_via_hosts(routes, source_row, url, sink, iptv::http::kMaxListBytes,
                                     control, headers, AskGzip::if_shown);
            list_result = response;
            ok = response.status == iptv::http::Status::ok && splitter.complete() &&
                 splitter.found();
            if (!ok)
                step = response.status != iptv::http::Status::ok ? "the list download"
                       : !splitter.found()                       ? "the list (no list in the reply)"
                                                                 : "the list (an entry refused)";
        }
    }
    if (ok && metadata && kind == VodKind::episodes)
    {
        std::size_t bytes = 0;
        for (auto it = metadata->begin(); it != metadata->end();)
        {
            fill_missing(it->second, parser.series_details);
            const auto size = it->first.size() + detail_bytes(it->second);
            if (size > 32u * 1024u * 1024u - bytes)
                it = metadata->erase(it);
            else
            {
                bytes += size;
                ++it;
            }
        }
    }
    const bool cancelled = control && control->cancelled && control->cancelled(control->context);
    if (cancelled)
        ok = false;
    diag::event("on-demand %s: %s%s after %llu ms; %u titles%s, %zu entries refused, %zu bytes, "
                "http %d, status %d, native 0x%08x%s; heap %zu MB",
                kind == VodKind::movies   ? "films"
                : kind == VodKind::series ? "shows"
                                          : "episodes",
                ok ? "loaded" : "failed at ", ok ? "" : step,
                static_cast<unsigned long long>((platform::monotonic_us() - started) / 1000),
                static_cast<unsigned>(catalog->size()),
                parser.full ? " (the first of a longer list)" : "", parser.skipped,
                list_result.bytes, list_result.http_status, static_cast<int>(list_result.status),
                static_cast<unsigned>(list_result.native_error),
                cancelled       ? ", cancelled"
                : categories_ok ? ""
                                : ", categories refused",
                platform::heap_live_bytes() >> 20);
    if (!ok)
    {
        catalog->Clear();
        if (metadata)
            metadata->clear();
        *error = "The provider's on-demand list could not be downloaded.";
    }
    else if (truncated)
        *truncated = parser.full;
    return ok;
}

void merge_vod_details(VodMetadata &metadata, std::size_t &bytes, const VodMetadata &unsaved,
                       const std::function<const VodDetails *(const std::string &)> &known,
                       const std::function<bool()> &cancelled)
{
    for (auto it = unsaved.begin(); it != unsaved.end() && !cancelled(); ++it)
        if (const auto found = metadata.find(it->first); found != metadata.end())
            fill_missing(found->second, it->second);
    for (auto it = metadata.begin(); it != metadata.end() && !cancelled();)
    {
        if (const auto *old = known(it->first))
            fill_missing(it->second, *old);
        const auto size = it->first.size() + detail_bytes(it->second);
        if (size > kMaxDetailBytes - bytes)
            it = metadata.erase(it);
        else
        {
            bytes += size;
            ++it;
        }
    }
}

// One worker's run. It owns or shares, unchanging, all it touches: no library, no Model.
// Its owner is the UI thread's, for admitted() alone.
struct VodJob final : jobs::Job
{
    enum class What
    {
        list,     // the saved list
        counts,   // the saved summary
        download, // the provider's list, then saved
        details,  // one title
        flush     // details not saved yet
    };
    enum class Phase
    {
        waiting, // for its turn at the file, or to begin
        reading,
        downloading,
        saving
    };
    VodJob(jobs::JobClass job_class, std::int64_t row, VodLibrary *library, What what)
        : Job(job_class, row, library), what(what), owner(library)
    {
    }
    const What what;
    VodLibrary *const owner;
    bool idle_lists = false; // a long list: no other library's is on its way meanwhile
    bool prepared = false;   // admitted, with its copies made
    // ---- copies made by the frame loop, not changed once the worker runs ----
    std::string key, path, cache, series, user_agent, referrer, extra_headers;
    VodKind kind = VodKind::movies;
    std::uint64_t source_id = 0;
    std::int64_t source_row = 0;
    iptv::XtreamCredentials account;
    std::shared_ptr<const VodMetadata> known; // the details held so far, and those over them
    VodMetadata newer;
    std::string detail_id, detail_provider_id;
    VodDetails detail;
    std::size_t other_bytes = 0; // of the details beside this one
    VodMetadata unsaved;         // details the file lacks
    bool save = true;
    HostRoutes *routes = nullptr; // locks for itself, outlives every job
    CacheGate *gate = nullptr;    // the same
    // ---- between the two ----
    std::atomic<Phase> phase{Phase::waiting};
    std::atomic<unsigned> titles{0};
    // ---- the answer, read once ended ----
    // deferred: a list being saved had the file; unsaved_written: the details it lacked are in.
    bool ok = false, saved_ok = false, deferred = false, unsaved_written = false, truncated = false,
         east_asian = false, korean = false;
    iptv::Catalog catalog;
    VodMetadata metadata;
    std::size_t metadata_bytes = 0;
    VodSummary summary;
    std::uint64_t saved = 0;
    unsigned saved_titles = 0, catalog_ms = 0, details_ms = 0;
    VodStatus error = VodStatus::none;

    bool reads() const
    {
        return what == What::list || what == What::counts;
    }
    bool admitted() override
    {
        return owner->begin(*this);
    }
    // Let go: what nobody will look at is freed here, not in the frame loop.
    void release_results() override
    {
        catalog.Clear();
        metadata = {};
    }
    void measure()
    {
        summary = vod_summary(catalog, saved);
        for (std::size_t i = 0; i < catalog.size() && (!east_asian || !korean); ++i)
        {
            const auto item = catalog[i];
            note_scripts(item.name, &east_asian, &korean);
            note_scripts(item.group_title, &east_asian, &korean);
            if (const auto found = metadata.find(std::string(item.id)); found != metadata.end())
                note_details(found->second);
        }
    }
    void note_details(const VodDetails &value)
    {
        note_scripts(value.plot, &east_asian, &korean);
        note_scripts(value.cast, &east_asian, &korean);
        note_scripts(value.genre, &east_asian, &korean);
    }
    const VodDetails *known_details(const std::string &id) const
    {
        if (const auto found = newer.find(id); found != newer.end())
            return &found->second;
        if (known)
            if (const auto found = known->find(id); found != known->end())
                return &found->second;
        return nullptr;
    }
    void read();
    void download(const iptv::http::RequestControl &control, iptv::http::RequestHeaders headers);
    void save_list(std::uint64_t turn);
    void fetch_details(const iptv::http::RequestControl &control,
                       iptv::http::RequestHeaders headers);
    void save_details();
    void run() override;
};

bool vod_needs_idle_lists(const jobs::Job &job)
{
    return static_cast<const VodJob &>(job).idle_lists;
}

// A library on its own: its jobs on a scheduler of its own, let in by the last poll()'s answer.
struct VodLibrary::Standalone final : jobs::Policy
{
    bool can_download = false, can_fetch = false;
    jobs::Scheduler jobs{this};
    jobs::Admit admit(const jobs::Job &job, const jobs::View &) override
    {
        using jobs::JobClass;
        const bool may =
            job.job_class() == JobClass::list_read || job.job_class() == JobClass::flush ||
            (job.job_class() == JobClass::details || !vod_needs_idle_lists(job) ? can_fetch
                                                                                : can_download);
        return may ? jobs::Admit::start : jobs::Admit::wait;
    }
    bool cancel_running(const jobs::Job &, const jobs::View &) override
    {
        return false;
    }
    std::uint32_t order(const jobs::Job &) const override
    {
        return 0;
    }
};

VodLibrary::VodLibrary() = default;
VodLibrary::~VodLibrary()
{
    const jobs::AllowBlocking teardown("~VodLibrary");
    shutdown();
}
jobs::Scheduler &VodLibrary::jobs()
{
    if (jobs_)
        return *jobs_;
    if (!own_)
        own_ = std::make_unique<Standalone>();
    return own_->jobs;
}
bool VodLibrary::freeing() const
{
    return jobs_ && jobs_->freeing();
}
// Done with a job that ended or never began. One let go freed its answer on its thread (or the
// free worker has it); what is left of one taken in goes to the free worker only when long, as
// the lists do, so the free worker holds nothing back for a small one.
void VodLibrary::put_away(std::shared_ptr<VodJob> &&job)
{
    if (!job)
        return;
    if (!job->ended())
        jobs().cancel(job); // queued: ended at once, unrun
    else if (jobs_ && !job->let_go() &&
             (job->catalog.size() > kFreedInPlace || job->metadata.size() > kFreedInPlace))
        jobs_->dispose(std::move(job));
    job.reset();
}
std::uint32_t VodLibrary::added(unsigned index) const
{
    // A playlist row's source_line is where it was in the file, and an episode's its number.
    return playlist_ || kind_ == VodKind::episodes || index >= catalog_.size()
               ? 0
               : catalog_[index].source_line;
}
const VodDetails &VodLibrary::details(std::string_view id) const
{
    static const VodDetails empty;
    const std::string key(id);
    if (const auto found = newer_.find(key); found != newer_.end())
        return found->second;
    if (metadata_)
        if (const auto found = metadata_->find(key); found != metadata_->end())
            return found->second;
    return empty;
}
void VodLibrary::request_details(unsigned index)
{
    if (kind_ != VodKind::movies || index >= catalog_.size())
        return;
    const auto item = catalog_[index];
    if (details(item.id).complete)
        return;
    // Kept until nothing else downloads: asked for during a list update or the guide's, the
    // details used to be dropped and the panel said the provider gave none.
    iptv::XtreamCredentials account = account_;
    std::string provider_id(item.tvg_id);
    if (playlist_ && !xtream_movie_address(item.url, &account, &provider_id))
        return; // a playlist from anywhere else has no details to ask for
    wanted_id_ = item.id;
    wanted_provider_id_ = std::move(provider_id);
    wanted_account_ = std::move(account);
    ++revision_;
}
bool VodLibrary::details_loading(std::string_view id) const
{
    return !id.empty() && (id == wanted_id_ || (detail_ && id == detail_->detail_id));
}

std::uint64_t VodLibrary::source_id() const
{
    return fingerprint_ ? fingerprint_ : iptv::XtreamSourceId(account_);
}
bool VodLibrary::loading() const
{
    return load_pending_ || read_;
}
bool VodLibrary::on_network() const
{
    return (job_ && job_->on_network()) || (detail_ && detail_->on_network()) ||
           std::any_of(retired_.begin(), retired_.end(),
                       [](const auto &job) { return job->on_network(); });
}
VodWait VodLibrary::retired_wait() const
{
    auto wait = VodWait::download;
    for (const auto &job : retired_)
        if (job->on_network())
            return VodWait::stopping;
        else if (!job->reads())
            wait = VodWait::saving;
    return wait;
}
bool VodLibrary::downloading() const
{
    return job_ != nullptr;
}
StatusLine<VodStatus> VodLibrary::status_line() const
{
    using Line = StatusLine<VodStatus>;
    const bool films = kind_ == VodKind::movies, episodes = kind_ == VodKind::episodes;
    // The download let go of before is still writing this very list.
    const VodJob *writer = nullptr;
    for (const auto &job : retired_)
        if (job->what == VodJob::What::download && job->key == key_ && job->cache == cache_ &&
            job->phase.load() == VodJob::Phase::saving)
            writer = job.get();
    const auto saving = [&](const VodJob &job) -> Line
    {
        if (episodes)
            return {VodStatus::saving_list};
        return {films ? VodStatus::saving_films : VodStatus::saving_shows,
                Level::ready,
                {group_digits(job.titles.load(std::memory_order_relaxed))}};
    };
    const auto waiting = [&]() -> Line
    {
        if (writer)
            return saving(*writer);
        const auto wait = retired_wait() != VodWait::download ? retired_wait() : wait_;
        return {wait == VodWait::stopping   ? VodStatus::wait_stopping
                : wait == VodWait::saving   ? VodStatus::wait_saving
                : wait == VodWait::channels ? VodStatus::wait_channels
                : wait == VodWait::guide    ? VodStatus::wait_guide
                                            : VodStatus::wait_other};
    };
    const auto reading = [&]() -> Line
    {
        return {films      ? VodStatus::reading_films
                : episodes ? VodStatus::reading_list
                           : VodStatus::reading_shows};
    };
    if (detail_ && detail_->on_network())
        return {VodStatus::loading_details};
    if (job_)
    {
        const unsigned titles = job_->titles.load(std::memory_order_relaxed);
        switch (job_->phase.load())
        {
        case VodJob::Phase::downloading:
            if (episodes)
                return {VodStatus::downloading_episodes};
            if (!titles)
                return {films ? VodStatus::downloading_films : VodStatus::downloading_shows};
            return {films ? VodStatus::downloading_films_count : VodStatus::downloading_shows_count,
                    Level::ready,
                    {group_digits(titles)}};
        case VodJob::Phase::saving:
            return saving(*job_);
        default:
            return {VodStatus::wait_other};
        }
    }
    if (read_ && gate_ && gate_->writing(read_->path))
        return writer ? saving(*writer) : Line{VodStatus::wait_saving};
    if (loading())
        return writer ? saving(*writer) : reading();
    if (!wanted_id_.empty())
        return {VodStatus::loading_details};
    return requested_ ? waiting() : status_;
}
std::vector<SavedVodList> VodLibrary::take_saved()
{
    return std::exchange(saved_lists_, {});
}
std::vector<SavedVodList> VodLibrary::take_interrupted()
{
    return std::exchange(interrupted_lists_, {});
}
void VodLibrary::dispose(iptv::Catalog &&catalog)
{
    if (jobs_ && catalog.size() > kFreedInPlace)
        jobs_->dispose(std::make_shared<const iptv::Catalog>(std::move(catalog)));
    catalog.Clear();
}
void VodLibrary::dispose(std::shared_ptr<const VodMetadata> &&metadata)
{
    if (jobs_ && metadata && metadata->size() > kFreedInPlace)
        jobs_->dispose(std::move(metadata));
    metadata.reset();
}
void VodLibrary::drop_details()
{
    dispose(std::move(metadata_));
    newer_.clear();
    metadata_bytes_ = 0;
}
void VodLibrary::drop_list()
{
    dispose(std::move(catalog_));
    drop_details();
    truncated_ = false;
    east_asian_ = korean_ = false;
}
void VodLibrary::drop_parked()
{
    dispose(std::move(parked_.catalog));
    dispose(std::move(parked_.metadata));
    parked_ = {};
}
unsigned VodLibrary::lists_coming() const
{
    const auto carries = [](const auto &job)
    {
        return job && job->kind != VodKind::episodes &&
               (job->what == VodJob::What::download || job->what == VodJob::What::list);
    };
    return static_cast<unsigned>(carries(job_)) + static_cast<unsigned>(carries(read_)) +
           static_cast<unsigned>(std::count_if(retired_.begin(), retired_.end(), carries));
}
unsigned VodLibrary::lists_held() const
{
    return static_cast<unsigned>(!playlist_ && kind_ != VodKind::episodes && !catalog_.empty()) +
           static_cast<unsigned>(!parked_.catalog.empty());
}
// The details the file lacks, each with its place in the list held.
VodMetadata VodLibrary::pending_details() const
{
    const auto found = unsaved_.find(file());
    if (found == unsaved_.end())
        return {};
    auto pending = found->second;
    for (auto &[id, detail] : pending)
        if (const auto at = catalog_.Find(id); at != iptv::Catalog::npos)
            detail.place = static_cast<std::uint32_t>(at);
    return pending;
}
bool VodLibrary::same_source(const VodLibrary &other) const
{
    return !playlist_ && !other.playlist_ && account_.server_url == other.account_.server_url &&
           account_.username == other.account_.username &&
           account_.password == other.account_.password && fingerprint_ == other.fingerprint_ &&
           source_row_ == other.source_row_ && cache_ == other.cache_ &&
           user_agent_ == other.user_agent_ && referrer_ == other.referrer_ &&
           extra_headers_ == other.extra_headers_;
}
void VodLibrary::configure(iptv::XtreamCredentials account, std::string cache,
                           RefreshSchedule schedule, std::string user_agent, std::string referrer,
                           std::string extra_headers, std::uint64_t fingerprint,
                           std::int64_t source_row)
{
    schedule_ = schedule;
    if (!playlist_ && account.server_url == account_.server_url &&
        account.username == account_.username && account.password == account_.password &&
        fingerprint == fingerprint_ && source_row == source_row_ && cache == cache_ &&
        user_agent == user_agent_ && referrer == referrer_ && extra_headers == extra_headers_)
        return;
    stop();
    playlist_ = nullptr;
    account_ = std::move(account);
    fingerprint_ = fingerprint;
    source_row_ = source_row;
    user_agent_ = std::move(user_agent);
    referrer_ = std::move(referrer);
    extra_headers_ = std::move(extra_headers);
    cache_ = std::move(cache);
    key_.clear();
    drop_list();
    drop_parked();
    summary_ = {};
    light_ = false;
    stale_ = false;
    catalog_saved_ = 0;
    loaded_ = false;
    status_ = {available() ? VodStatus::choose_kind : VodStatus::choose_source};
    ++revision_;
}
void VodLibrary::configure_like(const VodLibrary &source, bool reload)
{
    if (reload && !(downloading() && same_source(source)))
    {
        stop();
        key_.clear(); // Another browser may have refreshed the shared disk cache.
    }
    configure(source.account_, source.cache_, source.schedule_, source.user_agent_,
              source.referrer_, source.extra_headers_, source.fingerprint_, source.source_row_);
    routes_ = source.routes_;
    gate_ = source.gate_;
    jobs_ = source.jobs_;
    interrupted_ = source.interrupted_;
    catalog_saved_ = source.catalog_saved_;
    if (source.playlist_)
        configure_playlist(source.playlist_);
}
std::size_t VodLibrary::find_series(std::string_view series, std::uint64_t source) const
{
    if (!loaded_ || kind_ != VodKind::series || series.empty() || catalog_.source_id != source)
        return iptv::Catalog::npos;
    if (!playlist_)
    {
        const auto at = catalog_.Find(identifier(source, VodKind::series, series));
        return at != iptv::Catalog::npos && catalog_[at].source_id == source &&
                       catalog_[at].tvg_id == series
                   ? at
                   : iptv::Catalog::npos;
    }
    // Playlist show rows keep the representative episode ID, not an Xtream ID.
    for (unsigned at = 0; at < catalog_.size(); ++at)
        if (catalog_[at].source_id == source && catalog_[at].tvg_id == series)
            return at;
    return iptv::Catalog::npos;
}
void VodLibrary::configure_playlist(const iptv::Catalog *playlist)
{
    stop();
    playlist_ = playlist;
    account_ = {};
    fingerprint_ = 0;
    key_.clear();
    drop_list();
    loaded_ = false;
    status_ = {VodStatus::choose_kind};
    ++revision_;
}
void VodLibrary::playlist_updated()
{
    if (!playlist_ || key_.empty())
        return;
    const auto kind = kind_;
    const auto series = series_;
    key_.clear();
    select(kind, series);
}
void VodLibrary::invalidate(VodKind kind)
{
    if (playlist_)
        return;
    const auto key = list_key(kind);
    if (parked_.key == key)
        drop_parked();
    if (key_ != key)
        return;
    flush_due_ = true; // details fetched meanwhile are not in it
    if (loading() || (requested_ && !job_))
    {
        // Read again, or for the first time: it is there now, and downloaded only if still due.
        requested_ = false;
        load_pending_ = true;
        return;
    }
    stale_ |= !light_;
}
void VodLibrary::release()
{
    if (playlist_)
        return;
    drop_parked();
    if (busy())
    {
        // A read or download in flight keeps its list; it is reread when next chosen.
        stale_ = !light_;
        return;
    }
    key_.clear();
    light_ = stale_ = loaded_ = false;
    drop_list();
    summary_ = {};
    saved_ = 0;
    ++revision_;
}

void VodLibrary::set_aside()
{
    if (aside_)
        return;
    take_finished();
    aside_ = {kind_, series_, light_, downloading() || requested_ || force_after_load_,
              !key_.empty()};
    stop();
    key_.clear();
    light_ = stale_ = loaded_ = false;
    drop_parked();
    drop_list();
    summary_ = {};
    saved_ = 0;
    status_ = {};
    ++revision_;
}
void VodLibrary::take_back(bool again)
{
    const auto left = std::exchange(aside_, std::nullopt);
    if (!again || !left || !left->made)
        return;
    if (left->light)
        select_counts(left->kind, left->force);
    else
        select(left->kind, left->series, left->force);
}
void VodLibrary::choose_later(VodKind kind, const std::string &series, bool light, bool force)
{
    force |= aside_->made && aside_->force && aside_->kind == kind && aside_->series == series;
    aside_ = {kind, series, light, force, true};
}

// Providers commonly name episodes "Show S01E02"; unidentified episodes remain
// individually selectable instead of guessing a show from a broad category.
static std::string playlist_show(std::string_view name)
{
    for (std::size_t i = 1; i + 3 < name.size(); ++i)
    {
        if ((name[i] != 'S' && name[i] != 's') ||
            (name[i - 1] != ' ' && name[i - 1] != '.' && name[i - 1] != '-'))
            continue;
        auto end = i + 1;
        while (end < name.size() && name[end] >= '0' && name[end] <= '9')
            ++end;
        if (end == i + 1 || end + 1 >= name.size() || (name[end] != 'E' && name[end] != 'e') ||
            name[end + 1] < '0' || name[end + 1] > '9')
            continue;
        auto cut = i;
        while (cut && (name[cut - 1] == ' ' || name[cut - 1] == '.' || name[cut - 1] == '-'))
            --cut;
        if (cut)
            return std::string(name.substr(0, cut));
    }
    return std::string(name);
}
void VodLibrary::playlist_counts(const iptv::Catalog &playlist, unsigned *movies, unsigned *shows)
{
    unsigned films = 0;
    std::unordered_set<std::string> series;
    for (std::size_t i = 0; i < playlist.size(); ++i)
    {
        const auto entry = playlist[i];
        if (entry.media_kind == iptv::MediaKind::movie)
            ++films;
        else if (entry.media_kind == iptv::MediaKind::episode)
            series.insert(std::string(entry.group_title) + "\n" + playlist_show(entry.name));
    }
    *movies = films;
    *shows = static_cast<unsigned>(series.size());
}
// The provider ID never becomes a path component.
std::string vod_cache_file(const std::string &cache, VodKind kind, std::string_view series)
{
    return cache + ".vod-" + std::to_string(static_cast<int>(kind)) + "-" +
           std::to_string(iptv::CustomSourceId(series)) + ".sqlite3";
}
std::string VodLibrary::file() const
{
    return vod_cache_file(cache_, kind_, series_);
}
std::string VodLibrary::cache_file(VodKind kind) const
{
    return vod_cache_file(cache_, kind, {});
}
void VodLibrary::note_scripts()
{
    east_asian_ = korean_ = false;
    for (std::size_t i = 0; i < catalog_.size() && (!east_asian_ || !korean_); ++i)
    {
        ptv::note_scripts(catalog_[i].name, &east_asian_, &korean_);
        ptv::note_scripts(catalog_[i].group_title, &east_asian_, &korean_);
    }
}
void VodLibrary::select(VodKind kind, std::string series, bool force)
{
    if (!available())
        return;
    if (aside_)
    {
        choose_later(kind, series, false, force);
        return;
    }
    const auto key = list_key(kind, series);
    if (playlist_)
    {
        if (key == key_ && !force)
            return;
        kind_ = kind;
        series_ = std::move(series);
        key_ = key;
        catalog_.Clear();
        drop_details();
        catalog_.source_id = playlist_->source_id;
        std::unordered_set<std::string> shows;
        for (std::size_t i = 0; i < playlist_->size(); ++i)
        {
            const auto entry = (*playlist_)[i];
            if (entry.media_kind !=
                (kind == VodKind::movies ? iptv::MediaKind::movie : iptv::MediaKind::episode))
                continue;
            auto item = entry.Copy();
            if (kind != VodKind::movies)
            {
                const auto show = playlist_show(entry.name);
                // Keep identically named shows from separate provider categories apart.
                const auto show_id = std::string(entry.group_title) + "\n" + show;
                if (kind == VodKind::episodes && show_id != series_)
                    continue;
                if (kind == VodKind::series)
                {
                    if (!shows.insert(show_id).second)
                        continue;
                    item.tvg_id = show_id;
                    item.name = show;
                }
            }
            catalog_.Add(item);
        }
        loaded_ = true;
        note_scripts();
        status_ = {catalog_.empty() ? VodStatus::playlist_empty : VodStatus::playlist_titles};
        ++revision_;
        return;
    }
    if (key == key_ && !stale_ && light_ && downloading())
    {
        // Counted so far, wanted whole now: the same download brings it, and the saved list
        // is read beside it, to be used until then and after a failure.
        light_ = false;
        loaded_ = false;
        load_pending_ |= !read_ || read_->what != VodJob::What::list;
        ++revision_;
        return;
    }
    if (key == key_ && !light_ && !stale_)
    {
        if (loading())
        {
            force_after_load_ |= force && !job_;
            return;
        }
        if (busy())
            return;
        settle_status(force);
        return;
    }
    force |= key == key_ && requested_; // an update asked for and not begun is not forgotten
    // The saved list is read on the worker; the interface thread opens no file.
    stop();
    // Park the list being left in case it is wanted next; not beside one that is still being saved.
    Parked leaving;
    if (retired_.empty() && others_idle_ && loaded_ && !light_ && !stale_ &&
        kind_ != VodKind::episodes)
        leaving = {key_,
                   kind_,
                   std::move(catalog_),
                   std::move(metadata_),
                   std::move(newer_),
                   metadata_bytes_,
                   std::move(summary_),
                   saved_,
                   truncated_,
                   east_asian_,
                   korean_};
    kind_ = kind;
    series_ = std::move(series);
    key_ = key;
    light_ = stale_ = false;
    flush_due_ = true;
    drop_list();
    summary_ = {};
    loaded_ = false;
    saved_ = 0;
    ++revision_;
    if (!parked_.key.empty() && parked_.key == key)
    {
        catalog_ = std::move(parked_.catalog);
        metadata_ = std::move(parked_.metadata);
        newer_ = std::move(parked_.newer);
        metadata_bytes_ = parked_.metadata_bytes;
        summary_ = std::move(parked_.summary);
        saved_ = parked_.saved;
        truncated_ = parked_.truncated;
        east_asian_ = parked_.east_asian;
        korean_ = parked_.korean;
        loaded_ = true;
        parked_ = std::move(leaving);
        settle_status(force);
        diag::event("on-demand parked list back in use: %u titles; heap %zu MB",
                    static_cast<unsigned>(catalog_.size()), platform::heap_live_bytes() >> 20);
        return;
    }
    drop_parked();
    parked_ = std::move(leaving);
    load_pending_ = true;
    force_after_load_ = force;
}
// Once a list is in place (or found missing): whether it is refreshed now, and what to say.
void VodLibrary::settle_status(bool force)
{
    if (force || !loaded_ || refresh_due(schedule_, saved_, platform::unix_time()) ||
        saved_ < catalog_saved_ || (interrupted_ && interrupted_->contains(file())))
        requested_ = true;
    const bool empty = light_ ? summary_.titles == 0 : catalog_.empty();
    status_ = {empty ? VodStatus::provider_empty : VodStatus::saved_list};
}
void VodLibrary::select_counts(VodKind kind, bool force)
{
    if (!available())
        return;
    if (aside_)
    {
        choose_later(kind, {}, true, force);
        return;
    }
    if (playlist_)
    {
        select(kind, {}, force);
        summary_ = vod_summary(catalog_, 0);
        return;
    }
    const auto key = list_key(kind);
    if (key == key_ && !stale_ && downloading())
    {
        // Wanted whole so far, counted from now on: the same download brings the counts.
        if (!light_)
        {
            light_ = true;
            if (!loaded_)
            {
                summary_ = {};
                load_pending_ |= !read_;
            }
            drop_list();
            drop_parked();
            ++revision_;
        }
        return;
    }
    if (key == key_ && light_)
    {
        if (!busy())
            settle_status(force);
        return;
    }
    // A list held in full leaves its summary; otherwise the cache gives it.
    const bool held = key == key_ && loaded_ && !stale_ && !loading();
    force |= key == key_ && requested_;
    stop();
    kind_ = kind;
    series_.clear();
    key_ = key;
    light_ = true;
    stale_ = false;
    drop_list();
    drop_parked();
    ++revision_;
    if (held)
    {
        settle_status(force);
        return;
    }
    // A file read, however small: the worker.
    summary_ = {};
    loaded_ = false;
    saved_ = 0;
    load_pending_ = true;
    force_after_load_ = force;
}
bool VodLibrary::settle_retired()
{
    for (std::size_t i = 0; i < retired_.size();)
        if (retired_[i]->ended())
        {
            auto job = std::move(retired_[i]);
            retired_.erase(retired_.begin() + static_cast<std::ptrdiff_t>(i));
            reap(std::move(job));
        }
        else // its cancel is sent again by the scheduler's poll
            ++i;
    return !retiring();
}
// A job let go has ended. What it read was freed on its thread, or is on the free worker: only
// what it did to its file is looked at.
void VodLibrary::reap(std::shared_ptr<VodJob> job)
{
    note_saved(*job);
    if (job->what == VodJob::What::details)
        apply_details(*job);
    if (job->what == VodJob::What::download && job->saved_ok && !playlist_ &&
        job->cache == cache_ && job->source_id == source_id())
    {
        // It was past stopping: its list is on disk, newer than any held here.
        if (key_ == job->key && (requested_ || !loaded_) && !job_)
        {
            requested_ = false;
            load_pending_ = true;
        }
        else if (job->kind != VodKind::episodes)
            invalidate(job->kind);
    }
    put_away(std::move(job));
}
// Admitted, or ended with no thread: what the slot holds then.
bool VodLibrary::drop_unstarted(std::shared_ptr<VodJob> &slot)
{
    if (!slot || !slot->ended() || slot->ran())
        return false;
    if (slot->prepared)
        status_ = {VodStatus::not_started};
    ++revision_;
    put_away(std::move(slot));
    return true;
}
void VodLibrary::take_finished()
{
    for (auto *slot : {&read_, &detail_, &job_})
        if (!drop_unstarted(*slot) && *slot && (*slot)->ended() && (*slot)->let_go())
            reap(std::exchange(*slot, {})); // its results were freed: only its file counts
    // The saved copy first: a download done as well is newer.
    if (read_ && read_->ended())
    {
        auto job = std::exchange(read_, {});
        finish_read(*job);
        put_away(std::move(job));
    }
    if (detail_ && detail_->ended())
    {
        auto job = std::exchange(detail_, {});
        finish_details(*job);
        put_away(std::move(job));
    }
    if (job_ && job_->ended())
    {
        auto job = std::exchange(job_, {});
        finish_download(*job);
        put_away(std::move(job));
    }
}
void VodLibrary::poll(bool can_download, bool can_fetch)
{
    if (jobs_)
    {
        poll(); // the Model's admission decides
        return;
    }
    auto &scheduler = jobs();
    own_->can_download = can_download;
    own_->can_fetch = can_fetch;
    poll();
    scheduler.poll(); // cancels sent again, and what waits let in
}
void VodLibrary::poll()
{
    take_finished();
    (void)settle_retired();
    if (freeing())
    {
        unqueue();
        return; // never two long lists on their way while an old one is still in memory
    }
    if (load_pending_ && !read_ &&
        std::none_of(retired_.begin(), retired_.end(),
                     [](const auto &job) { return job->reads(); }))
        start_load();
    if (loading() || on_network() || detail_)
    {
        unqueue();
        return;
    }
    if (!wanted_id_.empty())
    {
        if (details(wanted_id_).complete)
            wanted_id_.clear();
        else
        {
            queue(static_cast<int>(VodJob::What::details)); // let in once the network is free
            return;
        }
    }
    if (job_)
    {
        unqueue();
        return;
    }
    if (flush_due_ && !playlist_)
    {
        const auto found = unsaved_.find(file());
        if (found == unsaved_.end() || found->second.empty())
            flush_due_ = false;
        else if (!gate_ || (!gate_->held(file()) && !gate_->held(CacheGate::staging(file()))))
        {
            unqueue();
            start_flush();
            return;
        }
    }
    // Episodes are few: they do not wait for a long list to be saved.
    const bool few = kind_ == VodKind::episodes;
    if (!requested_ || (!few && retiring()))
    {
        unqueue();
        return;
    }
    // Let in once the network is free and, unless few, the other libraries' lists are idle.
    queue(static_cast<int>(VodJob::What::download));
}
// What poll() would start once let in: queued until then, with nothing copied yet. Still
// requested meanwhile, and not on the network.
void VodLibrary::queue(int what)
{
    const auto kind = static_cast<VodJob::What>(what);
    if (!queued_ || queued_->ended() || queued_->what != kind || queued_->files().front() != file())
    {
        unqueue();
        const auto job_class = kind == VodJob::What::details ? jobs::JobClass::details : job_class_;
        queued_ = std::make_shared<VodJob>(job_class, source_row_, this, kind);
        queued_->idle_lists = kind == VodJob::What::download && kind_ != VodKind::episodes;
        jobs().submit(queued_, {file(), CacheGate::staging(file())});
    }
    jobs().admit_now(queued_); // at once when nothing is in the way, as before
    if (queued_ && queued_->ended())
        put_away(std::move(queued_)); // refused as it was let in: asked for again next poll
    for (auto *slot : {&job_, &detail_})
        (void)drop_unstarted(*slot);
}
void VodLibrary::unqueue()
{
    put_away(std::move(queued_)); // never ran: ended at once
}
// Admission (VodJob::admitted): what it needs, copied now, as when poll() started it.
bool VodLibrary::begin(VodJob &job)
{
    if (job.reads() || job.what == VodJob::What::flush)
        return true; // copied when made
    if (queued_.get() != &job || job.interrupted() || job.files().front() != file())
        return false;
    if (job.what == VodJob::What::details)
    {
        if (detail_ || wanted_id_.empty() || details(wanted_id_).complete)
            return false;
        prepare(job);
        start_details(job);
        detail_ = std::move(queued_);
    }
    else
    {
        if (job_ || !requested_)
            return false;
        if (!parked_.key.empty())
        {
            drop_parked(); // room for the list on its way
            if (freeing())
                return false;
        }
        requested_ = false;
        prepare(job);
        start_download(job);
        job_ = std::move(queued_);
    }
    job.prepared = true;
    ++revision_;
    return true;
}
void VodLibrary::prepare(VodJob &job) const
{
    job.key = key_;
    job.path = file();
    job.cache = cache_;
    job.kind = kind_;
    job.series = series_;
    job.source_id = source_id();
    job.source_row = source_row_;
    job.account = account_;
    job.user_agent = user_agent_;
    job.referrer = referrer_;
    job.extra_headers = extra_headers_;
    job.routes = routes_;
    job.gate = gate_;
}
// A read or a flush: no gate but the files, so it starts at once, as before.
void VodLibrary::launch(int kind)
{
    const auto what = static_cast<VodJob::What>(kind);
    auto job = std::make_shared<VodJob>(what == VodJob::What::flush ? jobs::JobClass::flush
                                                                    : jobs::JobClass::list_read,
                                        source_row_, this, what);
    prepare(*job);
    if (what == VodJob::What::flush)
        job->unsaved = pending_details();
    job->prepared = true;
    auto &slot = job->reads() ? read_ : detail_;
    jobs().submit(job, {job->path, CacheGate::staging(job->path)});
    jobs().admit_now(job);
    slot = std::move(job);
    if (!drop_unstarted(slot))
        ++revision_;
}
void VodLibrary::start_load()
{
    load_pending_ = false;
    launch(static_cast<int>(light_ ? VodJob::What::counts : VodJob::What::list));
}
void VodLibrary::start_download(VodJob &job)
{
    if (!light_)
    {
        job.known = metadata_;
        job.newer = newer_;
    }
    job.unsaved = pending_details();
    download_failed_ = false;
    diag::event("on-demand download starting: %s%s",
                kind_ == VodKind::movies   ? "films"
                : kind_ == VodKind::series ? "shows"
                                           : "episodes",
                loaded_ ? " (a saved list is shown meanwhile)" : "");
}
void VodLibrary::start_details(VodJob &job)
{
    job.detail_id = std::move(wanted_id_);
    job.detail_provider_id = std::move(wanted_provider_id_);
    job.account = std::move(wanted_account_);
    wanted_id_.clear();
    job.detail = details(job.detail_id);
    const auto held = detail_bytes(job.detail);
    job.other_bytes = metadata_bytes_ - std::min(metadata_bytes_, held);
    if (const auto at = catalog_.Find(job.detail_id); at != iptv::Catalog::npos)
        job.detail.place = static_cast<std::uint32_t>(at);
    job.unsaved = pending_details();
    if (playlist_)
    {
        // A playlist's film is on a server of no saved source: straight through.
        job.source_row = 0;
        job.save = false;
    }
    diag::event("on-demand download starting: title details");
}
void VodLibrary::start_flush()
{
    flush_due_ = false;
    launch(static_cast<int>(VodJob::What::flush));
}
void VodLibrary::retire(std::shared_ptr<VodJob> &slot)
{
    if (!slot)
        return;
    if (slot->queued()) // never began: nothing to wait for
    {
        put_away(std::move(slot));
        return;
    }
    if (!slot->ended()) // one that ended is reaped as it is: put_away sizes it
    {
        diag::event("on-demand work let go before it finished");
        jobs().cancel(slot);
    }
    retired_.push_back(std::move(slot)); // see poll() for what waits for it
}
void VodLibrary::stop()
{
    take_finished(); // just in time: its answer counts
    const bool active = busy() || requested();
    requested_ = false;
    wanted_id_.clear();
    load_pending_ = false;
    force_after_load_ = false;
    download_failed_ = false;
    unqueue();
    for (auto *slot : {&job_, &read_, &detail_})
        retire(*slot);
    if (!active)
        return;
    if (!loaded_ && !playlist_)
        key_.clear(); // chosen again, the saved list is read before anything is downloaded
    status_ = {loaded_ ? VodStatus::showing_saved : VodStatus::none};
    ++revision_;
}
void VodLibrary::interrupt(const std::string &prefix)
{
    // Never makes a scheduler: a library with none has nothing to end.
    auto *scheduler = jobs_ ? jobs_ : own_ ? &own_->jobs : nullptr;
    if (scheduler == nullptr)
        return;
    const auto end = [&](const std::shared_ptr<VodJob> &job)
    {
        if (job && job->files().front().starts_with(prefix))
            scheduler->interrupt_one(job);
    };
    for (const auto *slot : {&job_, &read_, &detail_, &queued_})
        end(*slot);
    for (const auto &job : retired_)
        end(job);
}
void VodLibrary::shutdown()
{
    stop();
    interrupt();
    while (!settle_retired())
    {
        jobs().resend_cancels(); // nothing polls here
        platform::sleep_ms(5);
    }
}
// What a worker did to its file.
void VodLibrary::note_saved(const VodJob &job)
{
    const SavedVodList list{job.kind, job.source_id, job.saved_titles, job.path};
    const bool whole = job.what == VodJob::What::download;
    if (whole && job.kind != VodKind::episodes)
    {
        if (job.saved_ok)
            saved_lists_.push_back(list);
        else if (job.ok && job.interrupted())
            interrupted_lists_.push_back(list);
    }
    if (whole ? job.saved_ok : job.unsaved_written)
    {
        auto &unsaved = unsaved_[job.path];
        for (const auto &[id, detail] : job.unsaved)
            unsaved.erase(id);
    }
    if (job.what == VodJob::What::details && job.save && job.ok)
    {
        if (job.saved_ok)
            unsaved_[job.path].erase(job.detail_id);
        else
            unsaved_[job.path][job.detail_id] = job.detail;
    }
    flush_due_ |= whole || job.deferred;
    if (const auto found = unsaved_.find(job.path);
        found != unsaved_.end() && found->second.empty())
        unsaved_.erase(found);
}
void VodLibrary::apply_details(VodJob &job)
{
    // The list may have changed since; another source's never has the same identity.
    if (!job.ok || !loaded_ || key_ != job.key ||
        catalog_.Find(job.detail_id) == iptv::Catalog::npos)
        return;
    const auto &old = details(job.detail_id);
    const auto before = detail_bytes(old);
    if (!old.complete && before == 0 && !newer_.contains(job.detail_id) &&
        !(metadata_ && metadata_->contains(job.detail_id)))
        metadata_bytes_ += job.detail_id.size();
    metadata_bytes_ =
        metadata_bytes_ - std::min(metadata_bytes_, before) + detail_bytes(job.detail);
    newer_[job.detail_id] = std::move(job.detail);
    east_asian_ |= job.east_asian;
    korean_ |= job.korean;
}
// The one place that decides what is kept of a list that arrived: light_, as it is now.
void VodLibrary::adopt(VodJob &job)
{
    dispose(std::move(catalog_));
    drop_details();
    if (light_)
        dispose(std::move(job.catalog)); // the list is in the cache
    else
    {
        catalog_ = std::move(job.catalog);
        metadata_ = std::make_shared<const VodMetadata>(std::move(job.metadata));
        metadata_bytes_ = job.metadata_bytes;
        east_asian_ = job.east_asian;
        korean_ = job.korean;
        truncated_ = job.truncated;
        // Fetched meanwhile, and not in the file yet.
        if (const auto found = unsaved_.find(job.path); found != unsaved_.end())
            for (const auto &[id, detail] : found->second)
                if (catalog_.Find(id) != iptv::Catalog::npos)
                    newer_[id] = detail;
    }
    summary_ = std::move(job.summary);
    saved_ = job.saved;
    loaded_ = true;
}
void VodLibrary::finish_read(VodJob &job)
{
    ++revision_;
    if (job.what == VodJob::What::counts && !light_)
        load_pending_ = true; // the list itself is wanted since
    else if (job.ok)
        adopt(job);
    else
    {
        drop_list();
        loaded_ = false;
        saved_ = 0;
        summary_ = {};
    }
    dispose(std::make_shared<const VodMetadata>(std::move(job.metadata)));
    if (load_pending_)
        return; // saved again since: read once more
    if (loaded_)
        diag::event("on-demand saved %s in use: %u titles, read in %u + %u ms; heap %zu MB",
                    light_ ? "counts" : "list", summary_.titles, job.catalog_ms, job.details_ms,
                    platform::heap_live_bytes() >> 20);
    if (job_)
        return; // read beside the list's own download: nothing more is asked for
    if (download_failed_)
    {
        download_failed_ = false;
        if (loaded_)
            status_.then.push_back(VodStatus::showing_saved);
        return;
    }
    settle_status(force_after_load_);
    force_after_load_ = false;
}
void VodLibrary::finish_details(VodJob &job)
{
    note_saved(job);
    ++revision_;
    if (job.what == VodJob::What::flush)
        return;
    apply_details(job);
    status_ = !job.ok
                  ? StatusLine<VodStatus>{job.error, Level::ready, {}, {VodStatus::showing_saved}}
              : job.saved_ok || job.deferred ? StatusLine<VodStatus>{VodStatus::up_to_date}
                                             : StatusLine<VodStatus>{VodStatus::not_saved};
}
void VodLibrary::finish_download(VodJob &job)
{
    note_saved(job);
    ++revision_;
    if (!job.ok)
    {
        download_failed_ = loading(); // the saved list is still on its way
        status_ = {job.error};
        if (loaded_)
            status_.then.push_back(VodStatus::showing_saved);
    }
    else
    {
        // Newer than the saved copy still being read.
        retire(read_);
        load_pending_ = force_after_load_ = stale_ = false;
        adopt(job);
        if (truncated_ && !light_ && !catalog_.empty())
        {
            status_ = {VodStatus::first_titles, Level::ready, {std::to_string(catalog_.size())}};
        }
        else
            status_ = {summary_.titles == 0 ? VodStatus::provider_empty
                       : job.saved_ok       ? VodStatus::up_to_date
                                            : VodStatus::not_saved};
    }
    dispose(std::make_shared<const VodMetadata>(std::move(job.metadata)));
    diag::event("on-demand download finished: status %d; %u titles; heap %zu MB",
                static_cast<int>(status_.code), summary_.titles, platform::heap_live_bytes() >> 20);
}
// The saved list and its details; false when missing, too old, or another source's.
static bool read_vod_cache(const std::string &path, std::uint64_t source_id, iptv::Catalog *catalog,
                           VodMetadata *metadata, std::uint64_t *saved, unsigned *catalog_ms,
                           unsigned *details_ms, const iptv::StoreControl *control,
                           jobs::Job *job = nullptr)
{
    iptv::StoreReport report;
    catalog->Clear();
    metadata->clear();
    const auto started = platform::monotonic_us();
    const bool ok =
        iptv::LoadCatalog(path, catalog,
                          {.allow_empty = true,
                           .quick_check = false,
                           .remove_backup = true, // VodJob::read holds the turn
                           .control = control},
                          &report) == iptv::StoreStatus::ok &&
        report.catalog_version >= 5 && catalog->source_id == source_id;
    const auto read = platform::monotonic_us();
    if (job)
        (void)job->checkpoint(jobs::point::read_rows);
    if (ok)
        *metadata = load_vod_metadata(path, *catalog, control);
    else
        catalog->Clear();
    *saved = ok ? report.saved_unix : 0;
    if (catalog_ms)
        *catalog_ms = static_cast<unsigned>((read - started) / 1000);
    if (details_ms)
        *details_ms = static_cast<unsigned>((platform::monotonic_us() - read) / 1000);
    return ok;
}
void VodJob::read()
{
    const Resource held(*this);
    const CacheTurn file(gate, path, [this] { return iptv::StoreWatch{&store()}.cancelled(); });
    if (!file)
        return;
    phase.store(Phase::reading);
    (void)checkpoint(jobs::point::read_open);
    if (what == What::counts)
    {
        summary = load_vod_summary(path, &store());
        if (!summary.valid && summary.source_id == source_id)
        {
            // Saved by an older version, which wrote the counts last: counted from the list.
            ok = read_vod_cache(path, source_id, &catalog, &metadata, &saved, &catalog_ms,
                                &details_ms, &store(), this);
            if (ok)
                summary = vod_summary(catalog, saved);
            catalog.Clear();
            metadata.clear();
        }
        ok = summary.valid && summary.source_id == source_id;
        saved = ok ? summary.saved_unix : 0;
        return;
    }
    ok = read_vod_cache(path, source_id, &catalog, &metadata, &saved, &catalog_ms, &details_ms,
                        &store(), this);
}
void VodJob::download(const iptv::http::RequestControl &control, iptv::http::RequestHeaders headers)
{
    std::string reason; // load_vod's English; the line shown is a code
    ok = load_vod(account, kind, series, &catalog, &control, &reason, &metadata, &headers,
                  &truncated, 0, source_id, routes, source_row, &titles);
    if (!ok) // as load_vod tells them apart
        error = iptv::ValidateXtreamCredentials(account) ? VodStatus::list_failed
                                                         : VodStatus::no_account;
}
void VodJob::save_list(std::uint64_t turn)
{
    const auto merging = platform::monotonic_us();
    titles.store(static_cast<unsigned>(catalog.size()));
    merge_vod_details(
        metadata, metadata_bytes, unsaved, [this](const std::string &id)
        { return known_details(id); }, [this] { return cancelled(); });
    phase.store(Phase::waiting);
    const auto merge_ms = static_cast<unsigned>((platform::monotonic_us() - merging) / 1000);
    const Resource held(*this);
    const CacheTurn writing(gate, CacheGate::staging(path), turn, [this] { return cancelled(); });
    if (!writing || !begin_save())
    {
        ok = false;
        return;
    }
    phase.store(Phase::saving);
    (void)checkpoint(jobs::point::save_begin);
    saved = platform::unix_time();
    measure();
    saved_titles = static_cast<unsigned>(catalog.size());
    iptv::StoreReport report;
    std::optional<CacheTurn> file;
    saved_ok = save_vod_list(
        path, catalog, metadata, summary, &store(), &report,
        [&]
        {
            (void)checkpoint(jobs::point::save_swap);
            file.emplace(gate, path, [this] { return interrupted(); }, CacheGate::Use::write);
            return static_cast<bool>(*file);
        });
    diag::log("[save] on-demand %s: %s; %u titles, %zu with details, %zu bytes; merge %u ms, "
              "rows %u ms, details %u ms, commit %u ms, check %u ms, swap %u ms",
              kind == VodKind::movies   ? "films"
              : kind == VodKind::series ? "shows"
                                        : "episodes",
              saved_ok        ? "done"
              : interrupted() ? "ended early"
                              : "failed",
              saved_titles, metadata.size(), report.bytes, merge_ms, report.rows_ms,
              report.extra_ms, report.commit_ms, report.check_ms, report.swap_ms);
}
void VodJob::fetch_details(const iptv::http::RequestControl &control,
                           iptv::http::RequestHeaders headers)
{
    std::string url, reply;
    iptv::BuildXtreamApiUrl(account, "get_vod_info", &url);
    headers.credential_origin = account.server_url.c_str();
    url += "&vod_id=";
    constexpr char hex[] = "0123456789ABCDEF";
    for (const unsigned char c : detail_provider_id)
    {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '-' || c == '_')
            url += c;
        else
        {
            url += '%';
            url += hex[c >> 4];
            url += hex[c & 15];
        }
    }
    if (fetch(url, &reply, &control, &headers, routes, source_row))
    {
        JsonReader reader(reply);
        bool found = false;
        ok = ReadObject(&reader,
                        [&](const std::string &name, JsonReader *value)
                        {
                            if ((name == "info" || name == "movie_data") && value->Peek() == '{')
                            {
                                found = true;
                                return ReadObject(value,
                                                  [&](const std::string &field, JsonReader *part)
                                                  { return detail_field(field, part, detail); });
                            }
                            return value->SkipValue();
                        }) &&
             reader.Finished() && found;
    }
    if (!ok)
    {
        error = VodStatus::details_failed;
        return;
    }
    detail.complete = true;
    if (other_bytes + detail_id.size() + detail_bytes(detail) > kMaxDetailBytes)
    {
        ok = false;
        error = VodStatus::details_full;
        return;
    }
    note_details(detail);
}
// Waits for nobody: with a list being saved or read there, the frame loop keeps the details.
void VodJob::save_details()
{
    if (what == What::details && !save) // a playlist's titles are rebuilt from it: memory alone
    {
        saved_ok = true;
        return;
    }
    if (!begin_save())
    {
        ok = false;
        return;
    }
    phase.store(Phase::saving);
    const Resource held(*this);
    const CacheTurn writing(gate, CacheGate::staging(path));
    const CacheTurn file(gate, path, CacheGate::Use::write);
    deferred = !writing || !file;
    if (deferred)
        return;
    if (what == What::details)
    {
        unsaved.erase(detail_id);
        saved_ok = save_vod_metadata(path, {{detail_id, detail}}, detail.place, &store());
        if (!saved_ok)
            return;
    }
    unsaved_written =
        unsaved.empty() || save_vod_metadata(path, unsaved, iptv::Catalog::npos, &store());
}
void VodJob::run()
{
    if (cancelled())
        leave_network();
    else if (what == What::flush)
        save_details();
    else if (reads())
    {
        read();
        ok = ok && !iptv::StoreWatch{&store()}.cancelled(); // half a read is none
        if (ok && what == What::list)
        {
            for (const auto &[id, value] : metadata)
                metadata_bytes += id.size() + detail_bytes(value);
            measure();
        }
    }
    else
    {
        phase.store(Phase::downloading);
        const auto &control = request(); // this job's own: a recording or a preview may have one
        if (platform::network_init() == iptv::http::Status::ok)
        {
            const Resource network(*this);
            iptv::http::RequestHeaders headers{user_agent.c_str(), referrer.c_str()};
            headers.extra_headers = extra_headers.c_str();
            headers.credential_origin = account.server_url.c_str();
            if (what == What::details)
                fetch_details(control, headers);
            else
                download(control, headers);
            (void)checkpoint(jobs::point::parse);
            platform::network_shutdown();
        }
        else
            error = VodStatus::no_connection;
        // In the queue for the file first: details fetched from now on wait for this list.
        std::uint64_t turn = 0;
        if (ok && what == What::download && gate)
            turn = gate->queue(CacheGate::staging(path), CacheGate::Use::write);
        // Off the network before the save, which may take long: others download meanwhile.
        leave_network();
        if (ok && what == What::details)
            save_details();
        else if (ok)
            save_list(turn);
    }
    known.reset();
    newer.clear();
}
} // namespace ptv
