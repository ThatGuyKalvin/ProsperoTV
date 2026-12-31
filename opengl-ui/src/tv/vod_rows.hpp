// ProsperoTV - Today's on-demand lists as the source store's rows, one item at a time, and back.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_catalog.h"
#include "iptv_json.h"
#include "iptv_xtream.h"
#include "tv/source_store.hpp"
#include "tv/title_keys.hpp"
#include "tv/vod.hpp"
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ptv::vod_rows
{
// movies and series; episodes have no title list.
std::optional<store::Kind> store_kind(VodKind kind);

// The `tmdb` and `tmdb_id` of one list item, as its reader meets them. List items only: an id in
// a details answer is never read, so a title's group never moves when details arrive.
class TmdbFields
{
  public:
    static bool wants(std::string_view key)
    {
        return key == "tmdb" || key == "tmdb_id";
    }
    // Reads the value of a key wants() took; false when the item can't be read on.
    bool read(std::string_view key, iptv::json::JsonReader *value);
    void reset(); // before the next item

    std::optional<std::int64_t> id() const;

  private:
    struct Field
    {
        JsonType type = JsonType::missing;
        std::string text;
    };
    Field tmdb_, tmdb_id_;
};

// "7.25" as 725; 0 for none, a provider's "0" too.
int rating_hundredths(std::string_view rating);
std::string rating_text(int hundredths);
// VodDetails::year ("1999") as a number; 0 for none.
int year_number(std::string_view year);
// The provider's id and the source in an item id ("vod:<source>:<kind>:<id>"); empty or 0 when
// it is not one.
std::string_view provider_id(std::string_view id);
std::uint64_t source_of(std::string_view id);
// The container of a film or episode address: "mkv" in ".../10.mkv"; empty without one.
std::string_view url_extension(std::string_view url);

// A list's categories in the order their first title came, numbered from 1, with their counts.
// Holds the categories only. The numbers follow first appearance, so they can change from one
// save to the next: keep a category by its name, never by its number.
class Categories
{
  public:
    std::int64_t add(std::string_view name, bool adult);
    std::int64_t find(std::string_view name) const; // 0: none
    const std::vector<store::CategoryRow> &rows() const
    {
        return rows_;
    }

  private:
    std::vector<store::CategoryRow> rows_;
    std::map<std::string, std::size_t, std::less<>> at_;
};
// The name of `cat`; empty when the rows don't hold it.
std::string_view category_name(std::span<const store::CategoryRow> rows, std::int64_t cat);
// Today's summary, in the rows' `pos` order.
VodSummary summary_of(std::span<const store::CategoryRow> rows, std::uint64_t saved_unix,
                      std::uint64_t source_id);

// ---- to the store; texts point into the arguments ----
// A film or series of today's list; its category is counted in `categories`.
store::TitleIn title_in(VodKind kind, const iptv::ChannelView &item, const VodDetails &details,
                        std::optional<std::int64_t> tmdb, Categories &categories);
// What a title's details add to its row: nothing when only the list's picture is there.
std::optional<store::Details> details_row(std::string_view id, const VodDetails &details,
                                          std::string_view logo);
// An episode of today's list. Without a number from the provider it is read from the name. A
// plot or still the same as the series' is left out: episode_details() gives it back.
store::EpisodeRow episode_row(const iptv::ChannelView &item, const VodDetails &details,
                              const VodDetails &series, std::string_view series_name = {});

// ---- back to today's types ----
// False when the row's id is not an item id, or no address can be made from it.
bool title_channel(VodKind kind, const store::TitleRow &row, std::string_view category,
                   const iptv::XtreamCredentials &account, iptv::Channel *out);
VodDetails title_details(const store::TitleRow &row, const store::Details *details);
bool episode_channel(const store::EpisodeRow &row, const iptv::XtreamCredentials &account,
                     iptv::Channel *out);
// The series' details fill what an episode leaves empty, as the list did. An episode's own
// cast, genre, year and rating are not kept: the series' stand in.
VodDetails episode_details(const store::EpisodeRow &row, const VodDetails &series);

// A season and episode in a name: S01E02, s1.e2, "Season 1 Episode 2" in ten languages and
// Arabic, "Temporada 1 Capítulo 2", "1. Sezon 5. Bölüm", "T01 Cap 02", "5. Bölüm", "Episode 2",
// "Ep. 12", "EP05", a last "E02"; 1x02 only before a sign (- : | ·) or right after `series`.
// Season 0: not said; seasons past 999 are none.
struct EpisodeNumber
{
    int season = 0, episode = 0;
};
std::optional<EpisodeNumber> episode_in_name(std::string_view name, std::string_view series = {});

// ---- streaming: rows are handed on in batches, so no list is held whole ----
// Titles with copies of their texts, up to `most`, handed to `sink` when full and at finish().
// After the sink says false nothing more is taken.
class TitleBatch
{
  public:
    using Sink = std::function<bool(std::span<const store::TitleIn>)>;
    explicit TitleBatch(Sink sink, unsigned most = SourceStore::kBatchRows);
    bool add(const store::TitleIn &row);
    bool finish();
    std::size_t held() const
    {
        return rows_.size();
    }

  private:
    struct Held
    {
        store::TitleIn row;
        std::string id, name, logo, ext;
    };
    Sink sink_;
    unsigned most_;
    std::vector<Held> rows_;
    std::vector<store::TitleIn> out_;
    bool ok_ = true;
};
// The same for rows that own their texts (Details, EpisodeRow).
template <class Row> class RowBatch
{
  public:
    using Sink = std::function<bool(std::span<const Row>)>;
    explicit RowBatch(Sink sink, unsigned most = SourceStore::kBatchRows)
        : sink_(std::move(sink)), most_(most ? most : 1)
    {
    }
    bool add(Row row)
    {
        if (!ok_)
            return false;
        rows_.push_back(std::move(row));
        return rows_.size() < most_ || finish();
    }
    bool finish()
    {
        if (ok_ && !rows_.empty())
            ok_ = sink_(std::span<const Row>(rows_));
        rows_.clear();
        return ok_;
    }
    std::size_t held() const
    {
        return rows_.size();
    }

  private:
    Sink sink_;
    unsigned most_;
    std::vector<Row> rows_;
    bool ok_ = true;
};

// One row of a saved list (.vod-0/1), as a cursor over its `channels` table and the row's
// `vod_title_details` give it: a poster read as NULL is passed empty. Texts point into the
// arguments. A saved list kept no TMDB id.
struct LegacyTitle
{
    store::TitleIn title;
    std::optional<store::Details> details;
};
LegacyTitle legacy_title(VodKind kind, const iptv::ChannelView &row, const VodDetails *details,
                         Categories &categories);
} // namespace ptv::vod_rows
