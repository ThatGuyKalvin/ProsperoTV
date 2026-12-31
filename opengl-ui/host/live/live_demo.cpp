// ProsperoTV - The live preview's invented sources: channels, a guide, films and series.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "live_demo.hpp"

#include "host_platform.hpp"
#include "iptv_catalog.h"
#include "iptv_store.h"
#include "iptv_xtream.h"
#include "tv/library.hpp"
#include "tv/model.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

namespace live
{

namespace
{

constexpr char kLogo[] = "https://logos.example.invalid/demo.png";
constexpr char kGuide[] = "https://guide.example.invalid/demo.xml";
constexpr int kChannels = 24;

const iptv::XtreamCredentials &account()
{
    static const iptv::XtreamCredentials credentials{"https://provider.example.invalid", "viewer",
                                                     "demo"};
    return credentials;
}

void write_guide(std::ostream &out)
{
    constexpr const char *kShows[] = {
        "Football: Afternoon match", "Around the world", "The big interview", "Basketball tonight",
        "Family favourites",         "Evening report",   "At the movies"};
    const auto stamp = [](std::time_t at)
    {
        char text[32];
        std::tm fields{};
        gmtime_r(&at, &fields);
        std::strftime(text, sizeof(text), "%Y%m%d%H%M%S +0000", &fields);
        return std::string(text);
    };
    const std::time_t hour = std::time(nullptr) / 3600 * 3600;
    out << "<tv>";
    for (int channel = 0; channel < kChannels; ++channel)
        for (int at = -24; at < 48; ++at)
            out << "<programme channel=\"demo" << channel << "\" start=\""
                << stamp(hour + at * 3600) << "\" stop=\"" << stamp(hour + (at + 1) * 3600)
                << "\"><title>" << kShows[(channel + at + 24) % 7]
                << "</title><desc>Coverage, interviews and highlights from today's events."
                   "</desc></programme>";
    out << "</tv>";
}

// Invented names for --large, each one different: "Amber Harbor 004211".
std::string invented(unsigned index)
{
    static constexpr const char *kFirst[] = {
        "Amber",   "Birch",   "Cobalt", "Dune",   "Ember",  "Fable", "Garnet", "Hollow", "Iris",
        "Juniper", "Kestrel", "Linen",  "Meadow", "Nimbus", "Opal",  "Pebble", "Quill",  "Russet",
        "Saffron", "Tidal",   "Umber",  "Velvet", "Willow", "Xenon", "Yarrow", "Zephyr"};
    static constexpr const char *kSecond[] = {"Harbor", "Valley",   "Lantern", "Orchard",
                                              "Signal", "Meridian", "Current", "Beacon"};
    char text[64];
    std::snprintf(text, sizeof(text), "%s %s %06u", kFirst[index % 26], kSecond[index / 26 % 8],
                  index);
    return text;
}

void write_large(std::ostream &out)
{
    constexpr unsigned kCount = 55000;
    for (unsigned i = 0; i < kCount; ++i)
        out << "#EXTINF:-1 tvg-id=\"large" << i << "\" group-title=\"Large / "
            << (i % 3 == 0   ? "Sports"
                : i % 3 == 1 ? "News"
                             : "Family")
            << "\"," << invented(i) << "\nhttps://stream.example.invalid/live/large/" << i
            << ".ts\n";
    for (unsigned i = 0; i < kCount; ++i)
        out << "#EXTINF:-1 group-title=\"" << (i % 2 != 0 ? "Drama" : "Family") << "\","
            << invented(i * 7u + 3u) << " (" << 1990 + i % 36 << ")"
            << "\nhttps://stream.example.invalid/movie/u/p/large" << i << ".mp4\n";
}

// Demo channels with logos, a guide and catch-up, films and episodes, then the sample's
// thousands of channels.
bool write_playlist(std::ostream &out, const std::string &sample, bool large)
{
    out << "#EXTM3U x-tvg-url=\"" << kGuide << "\"\n";
    for (int i = 0; i < kChannels; ++i)
        out << "#EXTINF:-1 tvg-id=\"demo" << i << "\" tvg-logo=\"" << kLogo
            << "\" catchup=\"default\" catchup-days=\"1\" catchup-source=\"https://"
               "archive.example.invalid/"
            << i << "?start={utc}&end={utcend}\" group-title=\"Demo / "
            << (i % 3 == 0   ? "Sports"
                : i % 3 == 1 ? "News"
                             : "Family")
            << "\",Demo Channel " << (i < 9 ? "0" : "") << i + 1
            << "\nhttps://stream.example.invalid/live/" << i << ".ts\n";
    constexpr const char *kFilms[] = {
        "A Journey Through the Valley (2026)", "Midnight on the Coast (2025)",
        "The Little Astronomer (2024)",        "Letters From the Harbour (2023)",
        "Beyond the Last Orchard (2022)",      "The Clockmaker's Daughter (2021)"};
    int id = 0;
    for (int copy = 1; copy <= 8; ++copy)
        for (const char *film : kFilms)
        {
            const std::string name =
                copy == 1 ? film : "Part " + std::to_string(copy) + ": " + film;
            out << "#EXTINF:-1 tvg-logo=\"" << kLogo << "\" group-title=\""
                << (id % 2 != 0 ? "Drama" : "Family") << "\"," << name
                << "\nhttps://stream.example.invalid/movie/u/p/" << id << ".mp4\n";
            ++id;
        }
    // One film twice, in two categories: the Version menu.
    for (const char *group : {"Drama", "Ultra HD"})
        out << "#EXTINF:-1 tvg-logo=\"" << kLogo << "\" group-title=\"" << group
            << "\",Lantern Bay (2024)\nhttps://stream.example.invalid/movie/u/p/" << id++
            << ".mp4\n";
    for (const char *show : {"Our Changing Planet", "The Night Shift", "Small Town Stories"})
        for (int season = 1; season <= 2; ++season)
            for (int episode = 1; episode <= 6; ++episode)
                out << "#EXTINF:-1 tvg-logo=\"" << kLogo << "\" group-title=\"Documentaries\","
                    << show << " S0" << season << "E0" << episode
                    << "\nhttps://stream.example.invalid/series/u/p/" << ++id << ".mp4\n";
    if (large)
        write_large(out);
    std::ifstream in(sample, std::ios::binary);
    std::string header;
    std::getline(in, header);
    out << in.rdbuf();
    return in.good() || in.eof();
}

// LIVE_DELAY_MS: each answer's wait, 0 to 120000 ms (300 unset); anything else is said and
// ignored.
unsigned live_delay_ms()
{
    constexpr unsigned kDefault = 300, kMost = 120'000;
    const char *text = std::getenv("LIVE_DELAY_MS");
    if (text == nullptr || *text == '\0')
        return kDefault;
    char *end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (*end != '\0' || *text == '-')
    {
        std::fprintf(stderr, "LIVE_DELAY_MS=%s is not a number of ms: using %u\n", text, kDefault);
        return kDefault;
    }
    if (value > kMost)
    {
        std::fprintf(stderr, "LIVE_DELAY_MS=%s is over %u: using %u\n", text, kMost, kMost);
        return kMost;
    }
    return static_cast<unsigned>(value);
}
} // namespace

bool prepare_demo(const std::string &folder, const std::string &sample_playlist,
                  const std::string &logo, bool large)
{
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const std::string playlist = folder + "/playlist.m3u", guide = folder + "/guide.xml";
    bool ok = !error;
    const auto save = [&](const std::string &file, auto write)
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        write(out);
        out.close();
        ok = ok && !out.fail();
    };
    save(playlist,
         [&](std::ostream &out) { ok = write_playlist(out, sample_playlist, large) && ok; });
    save(guide, write_guide);

    host::reset();
    // An address with no answer of its own gets the playlist: any list one adds works. Each
    // answer waits LIVE_DELAY_MS, so the waits can be seen.
    host::set_network(true, playlist, live_delay_ms());
    host::set_network_response(kGuide, guide);
    host::set_network_response(kLogo, logo);

    int number = 0;
    const auto reply = [&](const std::string &url, std::string_view body)
    {
        const std::string file = folder + "/account-" + std::to_string(number++) + ".json";
        save(file, [&](std::ostream &out) { out << body; });
        host::set_network_response(url, file);
    };
    const auto response = [&](std::string_view action, std::string_view body)
    {
        std::string url;
        ok = iptv::BuildXtreamApiUrl(account(), action, &url) && ok;
        reply(url, body);
    };
    // Expires 1 July 2027, so Sources shows a date.
    response("", R"({"user_info":{"auth":1,"status":"Active","exp_date":"1814400000"}})");
    response("get_live_categories", R"([{"category_id":1,"category_name":"US / News"}])");
    response("get_live_streams", R"([{"stream_id":1,"name":"Account Channel 1","category_id":1},)"
                                 R"({"stream_id":2,"name":"Account Channel 2","category_id":1},)"
                                 R"({"stream_id":3,"name":"Account Channel 3","category_id":1}])");
    response("get_vod_categories", R"([{"category_id":1,"category_name":"US"},)"
                                   R"({"category_id":2,"category_name":"Drama","parent_id":1},)"
                                   R"({"category_id":3,"category_name":"Family","parent_id":1}])");
    response("get_vod_streams",
             R"JSON([{"stream_id":10,"name":"A journey through the valley (2026)",)JSON"
             R"JSON("container_extension":"mp4","category_id":2,)JSON"
             R"JSON("stream_icon":"https://logos.example.invalid/demo.png"},)JSON"
             R"JSON({"stream_id":11,"name":"Midnight on the coast (2026)",)JSON"
             R"JSON("container_extension":"mkv","category_id":2},)JSON"
             R"JSON({"stream_id":12,"name":"The little astronomer",)JSON"
             R"JSON("container_extension":"mp4","category_id":3}])JSON");
    response("get_series_categories", R"([{"category_id":4,"category_name":"Documentaries"}])");
    response("get_series", R"([{"series_id":20,"name":"Our changing planet","category_id":4,)"
                           R"("cover":"https://logos.example.invalid/demo.png"}])");
    std::string series;
    ok = iptv::BuildXtreamSeriesUrl(account(), "20", &series) && ok;
    reply(series,
          R"({"episodes":{"1":[)"
          R"({"id":200,"title":"The world beneath our feet","episode_num":1,)"
          R"("container_extension":"mp4"},)"
          R"({"id":201,"title":"Ocean currents","episode_num":2,"container_extension":"mp4"}],)"
          R"("2":[{"id":210,"title":"A new chapter","episode_num":1,)"
          R"("container_extension":"mp4"}]}})");
    return ok;
}

bool add_demo_sources(const std::string &data_dir)
{
    ptv::Library library;
    if (!library.open(data_dir + "/prosperotv-library.sqlite3"))
        return false;
    // The slots the first playlist and the first account have always had.
    ptv::SavedSource playlist;
    playlist.id = 2;
    playlist.kind = 1;
    playlist.name = "Demo playlist";
    playlist.url = host::kPlaylistUrl;
    ptv::SavedSource provider;
    provider.id = 3;
    provider.kind = 2;
    provider.name = "Demo account";
    provider.url = account().server_url;
    provider.username = account().username;
    provider.password = account().password;
    return library.save_source(&playlist) && library.save_source(&provider) &&
           library.select_source(2) && library.close();
}

bool add_slow_sources(const std::string &data_dir, const std::string &folder)
{
    std::ifstream in(folder + "/playlist.m3u", std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    ptv::Library library;
    if (!in || !library.open(data_dir + "/prosperotv-library.sqlite3"))
        return false;
    bool ok = true;
    int n = 0;
    for (const char *name : {"Willow", "Kestrel"})
    {
        // Its own row again on a later start, else the first id no source has.
        ptv::SavedSource source;
        source.kind = 1;
        source.name = name;
        source.url = "https://list" + std::to_string(++n) + ".slow.example.invalid/list.m3u";
        std::int64_t id = 1;
        for (const auto &row : library.sources())
            id = std::max(id, row.id + 1);
        for (const auto &row : library.sources())
            if (row.url == source.url)
                id = row.id;
        source.id = id;
        if (!library.save_source(&source))
            return false;
        const auto all = library.sources();
        const auto saved = std::find_if(all.begin(), all.end(),
                                        [&](const auto &row) { return row.id == id; });
        if (saved == all.end())
            return false;
        const auto catalog = iptv::ParseExtendedM3u(text.str(), saved->fingerprint);
        const auto paths =
            ptv::SourcePaths::of(data_dir, id, static_cast<iptv::SourceKind>(source.kind));
        ok = ok && iptv::SaveCatalog(paths.catalog, catalog) == iptv::StoreStatus::ok;
    }
    return library.close() && ok;
}

} // namespace live
