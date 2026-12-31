// ProsperoTV - Today's on-demand lists as the store's rows: every field there and back.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "iptv_json.h"
#include "tv/source_store.hpp"
#include "tv/vod_rows.hpp"
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace ptv::vod_rows;
using ptv::SourceStore;
using ptv::VodDetails;
using ptv::VodKind;
namespace store = ptv::store;

const iptv::XtreamCredentials kAccount{"https://provider.invalid/sub", "user@home", "p&ss"};

struct Job : ptv::jobs::Job
{
    Job() : ptv::jobs::Job(ptv::jobs::JobClass::flush)
    {
    }
    void run() override
    {
    }
};
// The store is used from jobs only.
void work(const std::function<void(Job &)> &body)
{
    std::thread(
        [&]
        {
            Job job;
            body(job);
        })
        .join();
}

// Each item's TMDB id by provider id, read from the list's text as Parser::item will.
std::map<std::string, std::optional<std::int64_t>> tmdb_ids(std::string_view list,
                                                            std::string_view id_key)
{
    using namespace iptv::json;
    std::map<std::string, std::optional<std::int64_t>> out;
    ListSplitter splitter;
    TmdbFields tmdb; // one for the list, reset at each item
    EXPECT_TRUE(splitter.Feed(list,
                              [&](std::string_view text)
                              {
                                  JsonReader reader(text);
                                  tmdb.reset();
                                  std::string id;
                                  EXPECT_TRUE(
                                      ReadObject(&reader,
                                                 [&](const std::string &key, JsonReader *value)
                                                 {
                                                     if (TmdbFields::wants(key))
                                                         return tmdb.read(key, value);
                                                     if (key == id_key)
                                                         return value->StringOrScalar(&id, 64);
                                                     return value->SkipValue();
                                                 }));
                                  out.emplace(id, tmdb.id());
                                  return true;
                              }));
    return out;
}

class VodRows : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-vod-rows-XXXXXX";
        dir = mkdtemp(pattern);
        host::set_network(true, "");
        host::set_network_piece(7);
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir);
    }
    void reply(const std::string &url, std::string_view body)
    {
        const auto path = dir + "/response" + std::to_string(number++);
        std::ofstream(path) << body;
        host::set_network_response(url, path);
    }
    void response(std::string_view action, std::string_view body)
    {
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(kAccount, action, &url));
        reply(url, body);
    }
    struct Saved
    {
        std::vector<store::TitleRow> titles;
        std::vector<store::CategoryRow> categories;
        std::map<std::string, store::Details> details;
    };
    // Through the store's writer and back.
    Saved save(VodKind kind, const iptv::Catalog &catalog, const ptv::VodMetadata &metadata,
               const std::map<std::string, std::optional<std::int64_t>> &tmdb)
    {
        Saved out;
        const auto path = dir + "/lists.sqlite3";
        work(
            [&](Job &job)
            {
                const auto list = *store_kind(kind);
                auto file = SourceStore::open(path, catalog.source_id, store::Role::writer, job);
                ASSERT_TRUE(file);
                auto writer = file->write(list, 1700000000, job);
                ASSERT_TRUE(writer);
                Categories categories;
                std::vector<store::Details> details;
                TitleBatch batch([&](std::span<const store::TitleIn> rows)
                                 { return writer->stage(rows); }, 2);
                for (const auto item : catalog)
                {
                    const auto found = metadata.find(std::string(item.id));
                    const auto &extra = found == metadata.end() ? VodDetails{} : found->second;
                    ASSERT_TRUE(batch.add(title_in(kind, item, extra,
                                                   tmdb.at(std::string(item.tvg_id)), categories)));
                    if (auto row = details_row(item.id, extra, item.tvg_logo))
                        details.push_back(std::move(*row));
                }
                ASSERT_TRUE(batch.finish());
                ASSERT_TRUE(writer->categories(categories.rows()));
                for (;;)
                {
                    const auto step = writer->order_chunk();
                    ASSERT_NE(step, SourceStore::Writer::Step::failed);
                    if (step == SourceStore::Writer::Step::done)
                        break;
                }
                ASSERT_TRUE(writer->flip());
                writer.reset();
                ASSERT_TRUE(file->save_details(job, details));
                store::TitleQuery query;
                query.kind = list;
                const auto page = file->titles(job, query, {}, 500);
                ASSERT_EQ(page.state, store::Read::ok);
                out.titles = page.rows;
                out.categories = file->categories(job, list).rows;
                for (const auto &row : out.titles)
                    if (const auto read = file->details(job, row.id); !read.rows.empty())
                        out.details.emplace(row.id, read.rows[0]);
            });
        return out;
    }
    // Every field today's list holds, as the old list and the one made from the rows hold it.
    void expect_same(const iptv::ChannelView &was, const iptv::Channel &is)
    {
        EXPECT_EQ(is.id, was.id);
        EXPECT_EQ(is.source_id, was.source_id);
        EXPECT_EQ(is.name, was.name);
        EXPECT_EQ(is.url, was.url);
        EXPECT_EQ(is.tvg_id, was.tvg_id);
        EXPECT_EQ(is.tvg_logo, was.tvg_logo);
        EXPECT_EQ(is.group_title, was.group_title);
        EXPECT_EQ(is.adult, was.adult);
        EXPECT_EQ(is.media_kind, was.media_kind);
        EXPECT_EQ(is.source_line, was.source_line);
    }
    void expect_same(const VodDetails &was, const VodDetails &is)
    {
        EXPECT_EQ(is.plot, was.plot);
        EXPECT_EQ(is.cast, was.cast);
        EXPECT_EQ(is.genre, was.genre);
        EXPECT_EQ(is.year, was.year);
        EXPECT_EQ(is.rating, was.rating == "0" ? "" : was.rating); // a provider's 0 is no rating
        EXPECT_EQ(is.poster, was.poster);
        EXPECT_EQ(is.complete, was.complete);
    }
    void round_trip(VodKind kind, std::string_view list, std::string_view id_key,
                    std::size_t titles)
    {
        const host::NetworkScope network;
        iptv::Catalog catalog;
        ptv::VodMetadata metadata;
        std::string error;
        ASSERT_TRUE(ptv::load_vod(kAccount, kind, {}, &catalog, nullptr, &error, &metadata))
            << error;
        ASSERT_EQ(catalog.size(), titles);
        const auto tmdb = tmdb_ids(list, id_key);
        const auto saved = save(kind, catalog, metadata, tmdb);
        ASSERT_EQ(saved.titles.size(), titles);
        const auto summary = summary_of(saved.categories, 9, catalog.source_id);
        const auto today = ptv::vod_summary(catalog, 9);
        ASSERT_EQ(summary.categories.size(), today.categories.size());
        EXPECT_EQ(summary.titles, today.titles);
        for (std::size_t at = 0; at < today.categories.size(); ++at)
        {
            EXPECT_EQ(summary.categories[at].name, today.categories[at].name);
            EXPECT_EQ(summary.categories[at].titles, today.categories[at].titles);
            EXPECT_EQ(summary.categories[at].adult, today.categories[at].adult);
        }
        for (const auto &row : saved.titles)
        {
            SCOPED_TRACE(row.name);
            const auto at = catalog.Find(row.id);
            ASSERT_NE(at, iptv::Catalog::npos);
            EXPECT_EQ(row.tmdb, tmdb.at(std::string(catalog[at].tvg_id)));
            iptv::Channel back;
            ASSERT_TRUE(title_channel(kind, row, category_name(saved.categories, row.cat), kAccount,
                                      &back));
            expect_same(catalog[at], back);
            const auto found = saved.details.find(row.id);
            expect_same(
                metadata.at(row.id),
                title_details(row, found == saved.details.end() ? nullptr : &found->second));
        }
    }
    std::string dir;
    unsigned number = 0;
};

TEST_F(VodRows, AFilmListKeepsEveryFieldThroughTheStore)
{
    response("get_vod_categories",
             R"([{"category_id":3,"category_name":"Harbour Films"},)"
             R"({"category_id":4,"category_name":"Night Films","is_adult":1}])");
    const std::string list =
        R"([{"stream_id":10,"name":"Lantern Bay","container_extension":"mkv","category_id":3,)"
        R"("stream_icon":"https://image.invalid/10.png","added":"1700000123","tmdb":603,)"
        R"("releaseDate":"2019-04-02","rating":"7.25","plot":"A quiet harbour.",)"
        R"("cast":["Ann Vell","Odo Brask"],"genre":"Drama / Mystery"},)"
        R"({"stream_id":11,"name":"Copper Hill","category_id":4,"tmdb":"","tmdb_id":"8812",)"
        R"("year":"2021","rating_5based":3.5,"movie_image":"https://image.invalid/11-big.png"},)"
        R"({"stream_id":12,"name":"Grey Orchard","is_adult":"1","tmdb":"N/A","rating":"0"},)"
        R"({"stream_id":13,"name":"Zephyr Lane","container_extension":"mp4","category_id":3,)"
        R"("stream_icon":"https://image.invalid/13.png","tmdb_id":null}])";
    response("get_vod_streams", list);
    round_trip(VodKind::movies, list, "stream_id", 4);
}

TEST_F(VodRows, ASeriesListKeepsEveryFieldThroughTheStore)
{
    response("get_series_categories", R"([{"category_id":5,"category_name":"Harbour Shows"}])");
    const std::string list =
        R"([{"series_id":20,"name":"The Copper Coast","cover":"https://image.invalid/20.jpg",)"
        R"("category_id":5,"last_modified":"1700000999","added":"1600000000","tmdb":"4471",)"
        R"("releaseDate":"2018-01-01","rating":"8.5","plot":"Two towns.","cast":"Ivo Marr",)"
        R"("genre":"Comedy"},)"
        R"({"series_id":21,"name":"Lantern Bay Stories","added":"1600000500","tmdb_id":77.5}])";
    response("get_series", list);
    round_trip(VodKind::series, list, "series_id", 2);
}

TEST_F(VodRows, EpisodesKeepEveryFieldThroughTheStore)
{
    const host::NetworkScope network;
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(kAccount, "20", &url));
    reply(url, R"({"info":{"plot":"Two towns.","cast":"Ivo Marr","genre":"Comedy","rating":"8.5",)"
               R"("releaseDate":"2018-01-01","cover":"https://image.invalid/20.jpg"},)"
               R"("episodes":{"1":[{"id":200,"title":"Low Tide","episode_num":1,)"
               R"("container_extension":"mkv","info":{"plot":"The boats go out.","rating":"6",)"
               R"("releasedate":"2020-05-01","cast":"Una Fell","genre":"Thriller",)"
               R"("movie_image":"https://image.invalid/200.jpg"}},)"
               R"({"id":201,"title":"The Copper Coast S01E02","container_extension":"mp4",)"
               R"("stream_icon":"https://image.invalid/201.png","is_adult":"1"}],)"
               R"("2":[{"id":202,"title":"Fog","episode_num":3}]}})");
    iptv::Catalog catalog;
    ptv::VodMetadata metadata;
    std::string error;
    ASSERT_TRUE(
        ptv::load_vod(kAccount, VodKind::episodes, "20", &catalog, nullptr, &error, &metadata))
        << error;
    ASSERT_EQ(catalog.size(), 3u);
    VodDetails series;
    series.plot = "Two towns.";
    series.cast = "Ivo Marr";
    series.genre = "Comedy";
    series.rating = "8.5";
    series.year = "2018";
    series.poster = "https://image.invalid/20.jpg";
    std::vector<store::EpisodeRow> rows;
    for (const auto item : catalog)
        rows.push_back(
            episode_row(item, metadata.at(std::string(item.id)), series, "The Copper Coast"));
    // The second has no number from the provider: its name gives one.
    EXPECT_EQ(rows[1].season, 1);
    EXPECT_EQ(rows[1].number, 2);
    EXPECT_EQ(rows[0].name, "Low Tide");
    // The series' plot and picture are not kept twice.
    EXPECT_EQ(rows[0].plot, "The boats go out.");
    EXPECT_EQ(rows[0].still, "https://image.invalid/200.jpg");
    EXPECT_EQ(rows[1].plot, "");
    EXPECT_EQ(rows[1].still, "");
    EXPECT_EQ(rows[2].plot, "");
    std::vector<store::EpisodeRow> read;
    work(
        [&](Job &job)
        {
            auto file = SourceStore::open(dir + "/lists.sqlite3", catalog.source_id,
                                          store::Role::writer, job);
            ASSERT_TRUE(file);
            RowBatch<store::EpisodeRow> batch([&](std::span<const store::EpisodeRow> part)
                                              { return file->save_episodes(job, "20", 1, part); });
            for (const auto &row : rows)
                ASSERT_TRUE(batch.add(row));
            ASSERT_TRUE(batch.finish());
            const auto got = file->episodes(job, "20");
            ASSERT_EQ(got.state, store::Read::ok);
            read = got.rows;
        });
    ASSERT_EQ(read.size(), 3u);
    for (const auto &row : read)
    {
        SCOPED_TRACE(row.id);
        const auto at = catalog.Find(row.id);
        ASSERT_NE(at, iptv::Catalog::npos);
        iptv::Channel back;
        ASSERT_TRUE(episode_channel(row, kAccount, &back));
        auto was = iptv::Channel{};
        const auto item = catalog[at];
        was.id = item.id;
        was.source_id = item.source_id;
        was.name = item.name;
        was.url = item.url;
        was.tvg_id = item.tvg_id;
        was.group_title = item.group_title;
        was.media_kind = item.media_kind;
        was.source_line = item.source_line;
        if (row.id == rows[1].id)
        {
            // Numbered now, and its name, which says the number, is shown as it is.
            was.source_line = 100002u;
        }
        // Not kept yet: the gaps commit gives EpisodeRow the list's picture and `adult`.
        EXPECT_EQ(back.tvg_logo, "");
        EXPECT_FALSE(back.adult);
        if (row.id == rows[1].id)
        {
            EXPECT_EQ(item.tvg_logo, "https://image.invalid/201.png");
            EXPECT_TRUE(item.adult);
        }
        expect_same(was, back);
        // An episode's own cast, genre, year and rating are not kept: the series' stand in.
        auto details = metadata.at(row.id);
        if (row.id == rows[0].id)
        {
            EXPECT_EQ(details.rating, "6");
            EXPECT_EQ(details.year, "2020");
            EXPECT_EQ(details.cast, "Una Fell");
            EXPECT_EQ(details.genre, "Thriller");
            details.rating = series.rating;
            details.year = series.year;
            details.cast = series.cast;
            details.genre = series.genre;
        }
        expect_same(details, episode_details(row, series));
    }
}

TEST_F(VodRows, TheTmdbIdIsReadFromTheListOnly)
{
    const std::string list =
        R"([{"stream_id":1,"tmdb":603},{"stream_id":2,"tmdb":"603"},{"stream_id":3,"tmdb_id":604},)"
        R"({"stream_id":4,"tmdb":"0","tmdb_id":"605"},{"stream_id":5,"tmdb":null,"tmdb_id":"N/A"},)"
        R"({"stream_id":6,"tmdb":{"id":603}},{"stream_id":7,"tmdb":[603]},{"stream_id":8,"tmdb":true},)"
        R"({"stream_id":9,"tmdb":"60312345678901234567890123456789012345"},{"stream_id":10},)"
        R"({"stream_id":11,"tmdb":-3,"tmdb_id":606},{"stream_id":12,"tmdb":6.5}])";
    const auto ids = tmdb_ids(list, "stream_id");
    const std::map<std::string, std::optional<std::int64_t>> expected{
        {"1", 603},          {"2", 603},           {"3", 604},          {"4", 605},
        {"5", std::nullopt}, {"6", std::nullopt},  {"7", std::nullopt}, {"8", std::nullopt},
        {"9", std::nullopt}, {"10", std::nullopt}, {"11", 606},         {"12", std::nullopt}};
    EXPECT_EQ(ids, expected);
    // A title's row takes the list's id and nothing else; details have no place for one.
    iptv::Channel item;
    item.id = "vod:0000000000000001:0:1";
    item.name = "Lantern Bay";
    Categories categories;
    VodDetails details;
    details.plot = "A quiet harbour.";
    EXPECT_EQ(title_in(VodKind::movies, item, details, 603, categories).tmdb, 603);
    EXPECT_EQ(title_in(VodKind::movies, item, details, std::nullopt, categories).tmdb,
              std::nullopt);
}

TEST(VodRowsText, RatingsAndYearsGoBothWays)
{
    for (int hundredths = 1; hundredths <= 1000; ++hundredths)
        ASSERT_EQ(rating_hundredths(rating_text(hundredths)), hundredths) << hundredths;
    EXPECT_EQ(rating_text(725), "7.25");
    EXPECT_EQ(rating_text(750), "7.5");
    EXPECT_EQ(rating_text(800), "8");
    EXPECT_EQ(rating_hundredths("7.25"), 725);
    EXPECT_EQ(rating_hundredths("10"), 1000);
    for (const auto none : {"", "0", "11", "-1", "7a", ".5", "7.", "abc"})
        EXPECT_EQ(rating_hundredths(none), 0) << none;
    EXPECT_EQ(year_number("2019"), 2019);
    for (const auto none : {"", "19", "1879", "2201", "20x9"})
        EXPECT_EQ(year_number(none), 0) << none;
    EXPECT_EQ(provider_id("vod:00000000000000ff:1:42"), "42");
    EXPECT_EQ(source_of("vod:00000000000000ff:1:42"), 255u);
    EXPECT_EQ(provider_id("live:42"), "");
    EXPECT_EQ(source_of("vod:zz000000000000ff:1:42"), 0u);
    EXPECT_EQ(url_extension("https://a.invalid/movie/u/p/10.mkv"), "mkv");
    EXPECT_EQ(url_extension("https://a.invalid/player_api.php?action=x"), "");
    EXPECT_EQ(url_extension("https://a.invalid/movie/u/p/10"), "");
}

TEST(VodRowsText, EpisodeNumbersAreReadFromNamesInManyLanguages)
{
    struct Case
    {
        const char *name;
        int season, episode;
    };
    const Case cases[] = {
        {"Lantern Bay S01E02", 1, 2},
        {"Lantern Bay s1.e2", 1, 2},
        {"Lantern Bay S05E01-E02", 5, 1},
        {"Lantern Bay S03 E04", 3, 4},
        {"Lantern Bay 2x07 - Fog", 2, 7},
        {"Lantern Bay 2x07: Fog", 2, 7},
        {"Lantern Bay 2x07 \xc2\xb7 Fog", 2, 7},
        {"Lantern Bay Season 2 Episode 3", 2, 3},
        {"Lantern Bay Staffel 2 Folge 3", 2, 3},
        {"Lantern Bay Saison 2 Épisode 3", 2, 3},
        {"Lantern Bay Temporada 2 Episodio 3", 2, 3},
        {"Lantern Bay Sezon 2 Odcinek 3", 2, 3},
        {"Lantern Bay Seizoen 2 Aflevering 3", 2, 3},
        {"Lantern Bay Stagione 2 Episodio 3", 2, 3},
        {"Lantern Bay Sæson 2 Afsnit 3", 2, 3},
        {"Lantern Bay Säsong 2 Avsnitt 3", 2, 3},
        {"Lantern Bay Sezon 2 Bölüm 3", 2, 3},
        {"خليج الفانوس الموسم 2 الحلقة 3", 2, 3},
        {"خليج الفانوس الموسم ٢ الحلقة ٣", 2, 3},
        {"خليج الفانوس الموسم ۲ الحلقة ۱۲", 2, 12},
        {"Lantern Bay S\xd9\xa1"
         "E\xd9\xa2",
         1, 2},
        {"Lantern Bay T02 Cap 03", 2, 3},
        {"Lantern Bay 5. Bölüm", 0, 5},
        {"Lantern Bay Episode 4", 0, 4},
        {"خليج الفانوس حلقة 4", 0, 4},
        {"Lantern Bay E05", 0, 5},
        {"Lantern Bay Temporada 2 Capítulo 3", 2, 3},
        {"Lantern Bay Stagione 2 Ep 3", 2, 3},
        {"Lantern Bay Stagione 2 Ep. 3", 2, 3},
        {"Lantern Bay Ep. 12", 0, 12},
        {"Lantern Bay EP05", 0, 5},
        {"Lantern Bay 1. Sezon 5. Bölüm", 1, 5},
        {"خليج الفانوس الحلقة5", 0, 5},
        {"خليج الفانوس الموسم2 الحلقة\xe2\x80\x8f 3", 2, 3}, // joined, and a mark (RLM)
        {"Lantern Bay S999E01", 999, 1},
    };
    for (const auto &one : cases)
    {
        const auto found = episode_in_name(one.name);
        ASSERT_TRUE(found) << one.name;
        EXPECT_EQ(found->season, one.season) << one.name;
        EXPECT_EQ(found->episode, one.episode) << one.name;
    }
    for (const auto none :
         {"Lantern Bay", "Season Finale", "E05", "Lantern Bay 1080p", "Series 7", "Lantern Bay 4x4",
          "Lantern Bay Season 2", "The 4x100 Relay", "10x10", "Room 1x20", "Lantern Bay 2x07",
          "Lantern Bay S1000E01", "Lantern Bay Season 1200 Episode 1"})
        EXPECT_FALSE(episode_in_name(none)) << none;
    // Right after the series' name, 1x02 is one.
    const auto after = episode_in_name("Lantern Bay 2x07", "Lantern Bay");
    ASSERT_TRUE(after);
    EXPECT_EQ(after->season, 2);
    EXPECT_EQ(after->episode, 7);
    EXPECT_FALSE(episode_in_name("Room 1x20", "Lantern Bay"));
    EXPECT_FALSE(episode_in_name("Lantern Bay The 4x100 Relay", "Lantern Bay"));
}

TEST(VodRowsText, AnEpisodeNamedWithItsNumberShowsItOnce)
{
    store::EpisodeRow row;
    row.id = "vod:0000000000000001:2:7";
    row.season = 1;
    row.number = 2;
    row.name = "The Copper Coast S01E02";
    iptv::Channel shown;
    ASSERT_TRUE(episode_channel(row, kAccount, &shown));
    EXPECT_EQ(shown.name, "The Copper Coast S01E02");
    row.name = "The Copper Coast S01E03"; // another number: the provider's is said too
    ASSERT_TRUE(episode_channel(row, kAccount, &shown));
    EXPECT_EQ(shown.name, "Episode 2 \xc2\xb7 The Copper Coast S01E03");
    row.name = "Low Tide";
    ASSERT_TRUE(episode_channel(row, kAccount, &shown));
    EXPECT_EQ(shown.name, "Episode 2 \xc2\xb7 Low Tide");
}

TEST(VodRowsBatch, ABatchHoldsAtMostItsRowsAndCopiesTheirTexts)
{
    std::vector<std::vector<std::string>> seen;
    TitleBatch batch(
        [&](std::span<const store::TitleIn> rows)
        {
            auto &part = seen.emplace_back();
            for (const auto &row : rows)
                part.push_back(std::string(row.id) + "|" + std::string(row.name) + "|" +
                               std::string(row.logo) + "|" + std::string(row.ext));
            return true;
        },
        3);
    for (int at = 0; at < 10; ++at)
    {
        store::TitleIn row;
        const std::string id = "vod:0000000000000001:0:" + std::to_string(at), name = "Title",
                          logo = "logo", ext = "mkv";
        row.id = id;
        row.name = name;
        row.logo = logo;
        row.ext = ext;
        ASSERT_TRUE(batch.add(row));
        EXPECT_LT(batch.held(), 3u);
    }
    ASSERT_TRUE(batch.finish());
    ASSERT_EQ(seen.size(), 4u);
    ASSERT_EQ(seen[0].size(), 3u);
    for (int at = 0; at < 3; ++at)
        EXPECT_EQ(seen[0][at], "vod:0000000000000001:0:" + std::to_string(at) + "|Title|logo|mkv");
    EXPECT_EQ(seen[3].size(), 1u);
    EXPECT_EQ(seen[3][0], "vod:0000000000000001:0:9|Title|logo|mkv");

    const auto one = [](std::string id)
    {
        store::Details row;
        row.id = std::move(id);
        return row;
    };
    unsigned calls = 0;
    RowBatch<store::Details> details([&](std::span<const store::Details>) { return ++calls > 1; },
                                     2);
    EXPECT_TRUE(details.add(one("a")));
    EXPECT_FALSE(details.add(one("b"))); // refused: nothing more is taken
    EXPECT_FALSE(details.add(one("c")));
    EXPECT_FALSE(details.finish());
    EXPECT_EQ(calls, 1u);
}

TEST(VodRowsBatch, ASavedListIsReadARowAtATime)
{
    Categories categories;
    std::vector<std::string> ids;
    unsigned with_details = 0;
    for (int at = 0; at < 3; ++at)
    {
        // As a cursor over the saved list gives one row, with its details row if any.
        const std::string id = "vod:0000000000000001:0:" + std::to_string(at),
                          name = "Copper Hill " + std::to_string(at),
                          url = "https://provider.invalid/movie/u/p/" + std::to_string(at) + ".mkv",
                          logo = "https://image.invalid/" + std::to_string(at) + ".png",
                          group = at == 2 ? "Night Films" : "Harbour Films";
        iptv::ChannelView row;
        row.id = id;
        row.name = name;
        row.url = url;
        row.tvg_logo = logo;
        row.group_title = group;
        row.adult = at == 2;
        VodDetails details;
        details.plot = "A hill of copper.";
        details.year = "2015";
        const auto legacy =
            legacy_title(VodKind::movies, row, at == 1 ? &details : nullptr, categories);
        ids.emplace_back(legacy.title.id);
        EXPECT_EQ(legacy.title.tmdb, std::nullopt);
        EXPECT_EQ(legacy.title.ext, "mkv");
        EXPECT_EQ(legacy.title.year, at == 1 ? 2015 : 0);
        with_details += legacy.details ? 1 : 0;
        if (legacy.details)
        {
            EXPECT_EQ(legacy.details->plot, "A hill of copper.");
            EXPECT_EQ(legacy.details->poster, ""); // NULL: the list's picture
        }
    }
    EXPECT_EQ(ids.size(), 3u);
    EXPECT_EQ(with_details, 1u);
    ASSERT_EQ(categories.rows().size(), 2u);
    EXPECT_EQ(categories.rows()[0].titles, 2);
    EXPECT_EQ(categories.rows()[1].adult, 1);
    EXPECT_EQ(categories.find("Night Films"), 2);
    EXPECT_EQ(categories.find("Elsewhere"), 0);
    EXPECT_EQ(category_name(categories.rows(), 2), "Night Films");
    EXPECT_EQ(category_name(categories.rows(), 3), "");
    // Rows read back in another order are still found.
    std::vector<store::CategoryRow> shuffled{categories.rows()[1], categories.rows()[0]};
    EXPECT_EQ(category_name(shuffled, 1), "Harbour Films");
    EXPECT_EQ(category_name(shuffled, 2), "Night Films");
}
} // namespace
