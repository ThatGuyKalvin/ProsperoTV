// ProsperoTV - Today's on-demand lists as the source store's rows, one item at a time, and back.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/vod_rows.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <limits>

namespace ptv::vod_rows
{
namespace
{
constexpr std::size_t kMostTmdbBytes = 32; // longer is no id
// "vod:" 16 hex digits ":" kind ":"
constexpr std::size_t kIdPrefix = 4 + 16 + 1 + 1 + 1;

bool digits(std::string_view text)
{
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}
int small_number(std::string_view text, std::size_t most = 4)
{
    if (!digits(text) || text.size() > most)
        return -1;
    int out = 0;
    std::from_chars(text.data(), text.data() + text.size(), out);
    return out;
}
std::string season_group(int season)
{
    return "Season " + std::to_string(season);
}
std::string episode_prefix(int number)
{
    return "Episode " + std::to_string(number) + " \xc2\xb7 ";
}

// Folded as fold_spaced() folds a name.
struct Words
{
    std::vector<std::string> season, episode, alone, chapter, part;
};
const Words &words()
{
    static const Words folded = []
    {
        const auto fold = [](std::initializer_list<std::string_view> list)
        {
            std::vector<std::string> out;
            for (const auto word : list)
                out.push_back(fold_spaced(word));
            return out;
        };
        // en de fr es/pt pl/tr nl it da sv no, and Arabic.
        return Words{
            fold({"season", "staffel", "saison", "temporada", "sezon", "seizoen", "stagione",
                  "sæson", "säsong", "sasong", "sesong", "الموسم", "موسم"}),
            fold({"episode", "épisode", "folge", "episodio", "episódio", "bölüm", "bolum",
                  "aflevering", "odcinek", "afsnit", "avsnitt", "ep", "cap", "capitulo", "capítulo",
                  "الحلقة", "حلقة"}),
            fold({"episode", "épisode", "episodio", "episódio", "folge", "ep", "الحلقة", "حلقة"}),
            fold({"cap", "capitulo", "capítulo"}),
            fold({"bölüm", "bolum"}),
        };
    }();
    return folded;
}
bool among(const std::vector<std::string> &list, std::string_view word)
{
    return std::find(list.begin(), list.end(), word) != list.end();
}
constexpr int kMostSeason = 999;
constexpr std::string_view kSigns = "-:|.";
// A folded name in runs of digits, of letters, and single signs.
struct Token
{
    std::string_view text;
    std::size_t at = 0;
    bool number = false, sign = false, glued = false; // glued: no space before it
};
std::vector<Token> tokens(std::string_view text)
{
    std::vector<Token> out;
    bool glued = false;
    for (std::size_t at = 0; at < text.size();)
    {
        const char c = text[at];
        if (c == ' ')
        {
            glued = false;
            ++at;
            continue;
        }
        const auto kind = [&](char k)
        {
            return k >= '0' && k <= '9'                       ? 1
                   : kSigns.find(k) != std::string_view::npos ? 2
                   : k == ' '                                 ? 3
                                                              : 0;
        };
        const int here = kind(c);
        std::size_t end = at + 1;
        while (here != 2 && end < text.size() && kind(text[end]) == here)
            ++end;
        out.push_back({text.substr(at, end - at), at, here == 1, here == 2, glued});
        glued = true;
        at = end;
    }
    return out;
}
} // namespace

std::optional<store::Kind> store_kind(VodKind kind)
{
    switch (kind)
    {
    case VodKind::movies:
        return store::Kind::movies;
    case VodKind::series:
        return store::Kind::series;
    case VodKind::episodes:
        break;
    }
    return std::nullopt;
}

void TmdbFields::reset()
{
    tmdb_ = {};
    tmdb_id_ = {};
}
bool TmdbFields::read(std::string_view key, iptv::json::JsonReader *value)
{
    auto &field = key == "tmdb" ? tmdb_ : tmdb_id_;
    field = {};
    const char first = value->Peek();
    if (first == '{' || first == '[')
    {
        field.type = JsonType::other;
        return value->SkipValue();
    }
    if (first == '"')
    {
        field.type = JsonType::string;
        if (!value->String(&field.text))
            return false;
    }
    else
    {
        field.type = first == 'n'                   ? JsonType::null
                     : first == 't' || first == 'f' ? JsonType::boolean
                                                    : JsonType::number;
        if (!value->Scalar(&field.text))
            return false;
    }
    if (field.text.size() > kMostTmdbBytes)
        field = {JsonType::other, {}};
    return true;
}
std::optional<std::int64_t> TmdbFields::id() const
{
    return parse_tmdb_id({tmdb_.type, tmdb_.text}, {tmdb_id_.type, tmdb_id_.text});
}

int rating_hundredths(std::string_view rating)
{
    const auto dot = rating.find('.');
    const auto whole = rating.substr(0, dot);
    auto part = dot == std::string_view::npos ? std::string_view{} : rating.substr(dot + 1);
    if (!digits(whole) || whole.size() > 2 || (dot != std::string_view::npos && !digits(part)))
        return 0;
    part = part.substr(0, 2);
    int out = small_number(whole) * 100;
    if (!part.empty())
        out += small_number(part) * (part.size() == 1 ? 10 : 1);
    return out <= 1000 ? out : 0;
}
std::string rating_text(int hundredths)
{
    if (hundredths <= 0)
        return {};
    std::string out = std::to_string(hundredths / 100);
    if (const int part = hundredths % 100)
    {
        char text[4];
        std::snprintf(text, sizeof(text), "%02d", part);
        out.append(".").append(text, part % 10 ? 2 : 1);
    }
    return out;
}
int year_number(std::string_view year)
{
    const int out = small_number(year);
    return out >= 1880 && out <= 2200 ? out : 0;
}
std::string_view provider_id(std::string_view id)
{
    if (id.size() <= kIdPrefix || !id.starts_with("vod:") || id[20] != ':' ||
        id[kIdPrefix - 1] != ':')
        return {};
    return id.substr(kIdPrefix);
}
std::uint64_t source_of(std::string_view id)
{
    if (provider_id(id).empty())
        return 0;
    std::uint64_t out = 0;
    const auto hex = id.substr(4, 16);
    const auto read = std::from_chars(hex.data(), hex.data() + hex.size(), out, 16);
    return read.ec == std::errc{} && read.ptr == hex.data() + hex.size() ? out : 0;
}
std::string_view url_extension(std::string_view url)
{
    if (url.find_first_of("?#") != std::string_view::npos)
        return {};
    const auto slash = url.rfind('/');
    const auto file = slash == std::string_view::npos ? url : url.substr(slash + 1);
    const auto dot = file.rfind('.');
    return dot == std::string_view::npos ? std::string_view{} : file.substr(dot + 1);
}

std::int64_t Categories::add(std::string_view name, bool adult)
{
    auto found = at_.find(name);
    if (found == at_.end())
    {
        const auto at = rows_.size();
        rows_.push_back({static_cast<std::int64_t>(at + 1), std::string(name), 0, 0,
                         static_cast<std::int64_t>(at)});
        found = at_.emplace(std::string(name), at).first;
    }
    auto &row = rows_[found->second];
    ++row.titles;
    row.adult += adult ? 1 : 0;
    return row.cat;
}
std::int64_t Categories::find(std::string_view name) const
{
    const auto found = at_.find(name);
    return found == at_.end() ? 0 : rows_[found->second].cat;
}
std::string_view category_name(std::span<const store::CategoryRow> rows, std::int64_t cat)
{
    if (cat >= 1 && static_cast<std::uint64_t>(cat) <= rows.size() && rows[cat - 1].cat == cat)
        return rows[cat - 1].name;
    for (const auto &row : rows)
        if (row.cat == cat)
            return row.name;
    return {};
}
VodSummary summary_of(std::span<const store::CategoryRow> rows, std::uint64_t saved_unix,
                      std::uint64_t source_id)
{
    std::vector<const store::CategoryRow *> order;
    for (const auto &row : rows)
        order.push_back(&row);
    std::stable_sort(order.begin(), order.end(),
                     [](const auto *a, const auto *b) { return a->pos < b->pos; });
    VodSummary out;
    out.valid = true;
    out.saved_unix = saved_unix;
    out.source_id = source_id;
    constexpr std::int64_t most = std::numeric_limits<unsigned>::max();
    for (const auto *row : order)
    {
        const auto titles = static_cast<unsigned>(std::clamp<std::int64_t>(row->titles, 0, most));
        out.categories.push_back({row->name, titles,
                                  std::min(titles, static_cast<unsigned>(std::clamp<std::int64_t>(
                                                       row->adult, 0, most)))});
        out.titles += titles;
    }
    return out;
}

store::TitleIn title_in(VodKind kind, const iptv::ChannelView &item, const VodDetails &details,
                        std::optional<std::int64_t> tmdb, Categories &categories)
{
    store::TitleIn out;
    out.id = item.id;
    out.name = item.name;
    out.tmdb = tmdb;
    out.year = year_number(details.year);
    out.cat = categories.add(item.group_title, item.adult);
    out.added = item.source_line;
    out.adult = item.adult;
    out.logo = item.tvg_logo;
    out.rating = rating_hundredths(details.rating);
    if (kind == VodKind::movies)
        out.ext = url_extension(item.url);
    return out;
}
std::optional<store::Details> details_row(std::string_view id, const VodDetails &details,
                                          std::string_view logo)
{
    const bool list_picture = details.poster.empty() || details.poster == logo;
    if (list_picture && !details.complete && details.plot.empty() && details.cast.empty() &&
        details.genre.empty())
        return std::nullopt;
    return store::Details{std::string(id),
                          details.plot,
                          details.cast,
                          details.genre,
                          list_picture ? std::string() : details.poster,
                          details.complete};
}
store::EpisodeRow episode_row(const iptv::ChannelView &item, const VodDetails &details,
                              const VodDetails &series, std::string_view series_name)
{
    store::EpisodeRow out;
    out.season = static_cast<int>(item.source_line / 100000u);
    out.number = static_cast<int>(item.source_line % 100000u);
    out.id = item.id;
    std::string_view name = item.name;
    if (out.number)
    {
        if (const auto prefix = episode_prefix(out.number); name.starts_with(prefix))
            name.remove_prefix(prefix.size());
    }
    else if (const auto found = episode_in_name(name, series_name))
    {
        out.number = found->episode;
        if (!out.season)
            out.season = found->season;
    }
    out.name = name;
    // What the series gives is not kept twice: episode_details() fills it back.
    const auto &still = details.poster.empty() ? std::string(item.tvg_logo) : details.poster;
    if (still != series.poster)
        out.still = still;
    if (details.plot != series.plot)
        out.plot = details.plot;
    out.ext = url_extension(item.url);
    return out;
}

bool title_channel(VodKind kind, const store::TitleRow &row, std::string_view category,
                   const iptv::XtreamCredentials &account, iptv::Channel *out)
{
    const auto id = provider_id(row.id);
    if (id.empty() || kind == VodKind::episodes)
        return false;
    *out = {};
    if (kind == VodKind::series
            ? !iptv::BuildXtreamSeriesUrl(account, id, &out->url)
            : !iptv::BuildXtreamMediaUrl(account, false, id, row.ext, &out->url))
        return false;
    out->id = row.id;
    out->source_id = source_of(row.id);
    out->name = row.name;
    out->tvg_id = id;
    out->tvg_logo = row.logo;
    out->group_title = category;
    out->adult = row.adult;
    out->media_kind = kind == VodKind::movies ? iptv::MediaKind::movie : iptv::MediaKind::episode;
    out->source_line = static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(row.added, 0, std::numeric_limits<std::uint32_t>::max()));
    return true;
}
VodDetails title_details(const store::TitleRow &row, const store::Details *details)
{
    VodDetails out;
    if (details)
    {
        out.plot = details->plot;
        out.cast = details->cast;
        out.genre = details->genre;
        out.poster = details->poster;
        out.complete = details->complete;
    }
    if (row.year)
        out.year = std::to_string(row.year);
    out.rating = rating_text(row.rating);
    if (out.poster.empty())
        out.poster = row.logo;
    return out;
}
bool episode_channel(const store::EpisodeRow &row, const iptv::XtreamCredentials &account,
                     iptv::Channel *out)
{
    const auto id = provider_id(row.id);
    if (id.empty())
        return false;
    *out = {};
    if (!iptv::BuildXtreamMediaUrl(account, true, id, row.ext, &out->url))
        return false;
    const int season = std::clamp(row.season, 0, 999), number = std::clamp(row.number, 0, 99999);
    out->id = row.id;
    out->source_id = source_of(row.id);
    // A name that says its number is shown as it is.
    const auto named = episode_in_name(row.name);
    out->name = number && !(named && named->episode == number) ? episode_prefix(number) + row.name
                                                               : row.name;
    out->tvg_id = id;
    out->group_title = season_group(season);
    out->media_kind = iptv::MediaKind::episode;
    out->source_line =
        static_cast<std::uint32_t>(season) * 100000u + static_cast<std::uint32_t>(number);
    return true;
}
VodDetails episode_details(const store::EpisodeRow &row, const VodDetails &series)
{
    VodDetails out = series;
    out.complete = false;
    if (!row.plot.empty())
        out.plot = row.plot;
    if (!row.still.empty())
        out.poster = row.still;
    return out;
}

std::optional<EpisodeNumber> episode_in_name(std::string_view name, std::string_view series)
{
    std::string text(name);
    for (auto dot = text.find("\xc2\xb7"); dot != std::string::npos; dot = text.find("\xc2\xb7"))
        text.replace(dot, 2, " | ");
    const std::string folded = fold_spaced(text, kSigns);
    const auto list = tokens(folded);
    const auto &table = words();
    const auto token = [&](std::size_t at) { return at < list.size() ? list[at] : Token{}; };
    const auto is = [&](std::size_t at, std::string_view word)
    { return at < list.size() && !list[at].number && list[at].text == word; };
    const auto in = [&](std::size_t at, const std::vector<std::string> &words)
    { return at < list.size() && !list[at].number && among(words, list[at].text); };
    const auto number = [&](std::size_t at, std::size_t most = 4)
    { return at < list.size() && list[at].number ? small_number(list[at].text, most) : -1; };
    // Past a '.' sign: "Ep. 12", "1. Sezon".
    const auto past_dot = [&](std::size_t at) { return is(at, ".") ? at + 1 : at; };
    const std::string folded_series = fold_spaced(series, kSigns);
    const auto after_series = [&](std::size_t at)
    {
        if (folded_series.empty())
            return false;
        auto before = std::string_view(folded).substr(0, list[at].at);
        while (!before.empty() && before.back() == ' ')
            before.remove_suffix(1);
        return before == folded_series;
    };
    bool refused = false; // a season past 999: the name gives none
    const auto found = [&](int season, int episode) -> std::optional<EpisodeNumber>
    {
        refused = refused || (season > kMostSeason && episode >= 0);
        if (season < 0 || season > kMostSeason || episode < 0)
            return std::nullopt;
        return EpisodeNumber{season, episode};
    };
    for (std::size_t at = 0; at < list.size(); ++at)
    {
        std::optional<EpisodeNumber> match;
        // "S01E02", "s1.e2", "S01 E02", "S01EP02"
        if (is(at, "s") && number(at + 1) >= 0 && token(at + 1).glued)
            if (const auto e = past_dot(at + 2); is(e, "e") || is(e, "ep"))
                if (number(e + 1) >= 0)
                    match = found(number(at + 1), number(e + 1));
        // "1x02", only where it can't be part of a title: before a sign, or right after the
        // series' name.
        if (!match && number(at, 2) >= 0 && is(at + 1, "x") && token(at + 1).glued &&
            token(at + 2).glued && token(at + 2).text.size() >= 2 && number(at + 2, 3) >= 0 &&
            ((token(at + 3).sign && token(at + 3).text != ".") || after_series(at)))
            match = found(number(at), number(at + 2));
        // "Season 1 Episode 2", "Temporada 1 Capítulo 2", "Stagione 1 Ep. 2"
        if (!match && in(at, table.season) && number(at + 1) >= 0)
            if (const auto e = past_dot(at + 2); in(e, table.episode))
                match = found(number(at + 1), number(past_dot(e + 1)));
        // "1. Sezon 5. Bölüm"
        if (!match && number(at) >= 0)
            if (const auto s = past_dot(at + 1); in(s, table.season) && number(s + 1) >= 0)
                if (const auto e = past_dot(s + 2); in(e, table.part))
                    match = found(number(at), number(s + 1));
        // "T01 Cap 02"
        if (!match && is(at, "t") && number(at + 1, 3) >= 0 && token(at + 1).glued &&
            in(at + 2, table.chapter))
            match = found(number(at + 1, 3), number(past_dot(at + 3)));
        // "5. Bölüm"
        if (!match && number(at) >= 0 && in(past_dot(at + 1), table.part))
            match = found(0, number(at));
        // "Episode 4", "Ep. 12", "EP05", "الحلقة5"
        if (!match && in(at, table.alone))
            match = found(0, number(past_dot(at + 1)));
        // a last "E05"
        if (!match && at > 0 && is(at, "e") && at + 2 == list.size() && token(at + 1).glued &&
            token(at + 1).text.size() >= 2)
            match = found(0, number(at + 1));
        if (refused)
            return std::nullopt;
        if (match)
            return match;
    }
    return std::nullopt;
}

TitleBatch::TitleBatch(Sink sink, unsigned most) : sink_(std::move(sink)), most_(most ? most : 1)
{
    rows_.reserve(most_);
}
bool TitleBatch::add(const store::TitleIn &row)
{
    if (!ok_)
        return false;
    auto &held = rows_.emplace_back();
    held.row = row;
    held.id = row.id;
    held.name = row.name;
    held.logo = row.logo;
    held.ext = row.ext;
    return rows_.size() < most_ || finish();
}
bool TitleBatch::finish()
{
    if (ok_ && !rows_.empty())
    {
        out_.clear();
        for (const auto &held : rows_)
        {
            auto &row = out_.emplace_back(held.row);
            row.id = held.id;
            row.name = held.name;
            row.logo = held.logo;
            row.ext = held.ext;
        }
        ok_ = sink_(std::span<const store::TitleIn>(out_));
    }
    rows_.clear();
    out_.clear();
    return ok_;
}

LegacyTitle legacy_title(VodKind kind, const iptv::ChannelView &row, const VodDetails *details,
                         Categories &categories)
{
    static const VodDetails none;
    const auto &extra = details ? *details : none;
    // A saved list kept no TMDB id: the next refresh brings it.
    return {title_in(kind, row, extra, std::nullopt, categories),
            details_row(row.id, extra, row.tvg_logo)};
}
} // namespace ptv::vod_rows
