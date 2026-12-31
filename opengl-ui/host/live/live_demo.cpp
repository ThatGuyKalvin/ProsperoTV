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

#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

namespace live
{

namespace
{

constexpr char kLogo[] = "https://logos.example.invalid/demo.png";
constexpr char kArt[] = "https://art.example.invalid/";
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

// ---- pictures: invented, drawn here --------------------------------------------

// The address of a demo item's picture: kind is logo, poster or still.
std::string art_url(const char *kind, int number)
{
    return std::string(kArt) + kind + "/" + std::to_string(number) + ".png";
}

struct Rgb
{
    float r, g, b;
};
Rgb hue_rgb(float h, float s, float l)
{
    const float c = (1.0f - std::abs(2.0f * l - 1.0f)) * s;
    const float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    const float m = l - c / 2.0f;
    const int sector = static_cast<int>(h / 60.0f) % 6;
    const Rgb all[] = {{c, x, 0}, {x, c, 0}, {0, c, x}, {0, x, c}, {x, 0, c}, {c, 0, x}};
    return {all[sector].r + m, all[sector].g + m, all[sector].b + m};
}

// An abstract scene in the item's own colours: a sky, a sun and hills; logos are a badge on
// clear ground (light or dark ink) or, opaque, a card.
bool write_picture(const std::string &path, int width, int height, int seed, bool logo,
                   bool opaque, bool light_ink)
{
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    const float hue = static_cast<float>((seed * 47) % 360);
    const Rgb top = hue_rgb(hue, 0.55f, 0.55f), bottom = hue_rgb(std::fmod(hue + 40.0f, 360.0f),
                                                                 0.6f, 0.16f);
    const Rgb sun = hue_rgb(std::fmod(hue + 180.0f, 360.0f), 0.8f, 0.7f);
    const Rgb ink = light_ink ? Rgb{0.95f, 0.93f, 0.9f} : Rgb{0.12f, 0.1f, 0.1f};
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const float u = (x + 0.5f) / width, v = (y + 0.5f) / height;
            Rgb c{0, 0, 0};
            float a = 1.0f;
            if (logo && !opaque)
            {
                // A ring and a bar in the ink colour, clear around them.
                const float dx = (u - 0.3f) * width / height, dy = v - 0.5f;
                const float d = std::sqrt(dx * dx + dy * dy);
                const bool ring = d > 0.2f && d < 0.32f;
                const bool bar = u > 0.52f && u < 0.92f && v > 0.38f && v < 0.62f;
                c = ink;
                a = ring || bar ? 1.0f : 0.0f;
            }
            else
            {
                const float t = v;
                c = {top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t,
                     top.b + (bottom.b - top.b) * t};
                const float dx = (u - 0.62f) * width / height, dy = v - 0.36f;
                if (dx * dx + dy * dy < 0.018f)
                    c = sun;
                const float hill = 0.68f + 0.07f * std::sin(u * 6.0f + seed);
                if (v > hill)
                    c = {c.r * 0.35f, c.g * 0.35f, c.b * 0.4f};
            }
            auto *p = &pixels[(static_cast<std::size_t>(y) * width + x) * 4];
            p[0] = static_cast<std::uint8_t>(std::clamp(c.r, 0.0f, 1.0f) * 255.0f);
            p[1] = static_cast<std::uint8_t>(std::clamp(c.g, 0.0f, 1.0f) * 255.0f);
            p[2] = static_cast<std::uint8_t>(std::clamp(c.b, 0.0f, 1.0f) * 255.0f);
            p[3] = static_cast<std::uint8_t>(a * 255.0f);
        }
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = static_cast<png_uint_32>(width);
    png.height = static_cast<png_uint_32>(height);
    png.format = PNG_FORMAT_RGBA;
    const bool ok = png_image_write_to_file(&png, path.c_str(), 0, pixels.data(), 0, nullptr) != 0;
    png_image_free(&png);
    return ok;
}

// How the demo's pictures answer (--art), and the files they answer with.
class DemoArt
{
  public:
    DemoArt(std::string folder, ArtMode mode) : folder_(std::move(folder)), mode_(mode)
    {
        std::error_code error;
        std::filesystem::create_directories(folder_ + "/art", error);
    }
    // One item's picture; number picks its colours and, when mixed, its kind of answer.
    std::string add(const char *kind, int number)
    {
        const std::string url = art_url(kind, number);
        const std::string_view role(kind);
        const bool logo = role == "logo", still = role == "still";
        int width = logo ? 256 : still ? 320 : 300, height = logo ? 128 : still ? 180 : 450;
        bool opaque = !logo, light = number % 2 == 0;
        unsigned delay = mode_ == ArtMode::slow ? 2500 : 0;
        if (mode_ == ArtMode::missing)
            return url;
        if (mode_ == ArtMode::mixed)
            switch (number % 6)
            {
            case 1: // an odd shape for its place
                if (!logo)
                    width = 480, height = 270;
                opaque = true;
                break;
            case 2: // too small for its place
                width /= 2, height /= 2;
                break;
            case 3: // every candidate fails
                return url;
            case 4:
                delay = 3000;
                break;
            default:
                break;
            }
        const std::string file = folder_ + "/art/" + std::string(kind) + "-" +
                                 std::to_string(number) + "-" + std::to_string(width) + ".png";
        ok_ = write_picture(file, width, height, number, logo, opaque, light) && ok_;
        host::set_network_response(url, file);
        if (delay != 0)
            host::set_art_delay(url, delay);
        return url;
    }
    bool ok() const
    {
        return ok_;
    }

  private:
    std::string folder_;
    ArtMode mode_;
    bool ok_ = true;
};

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
bool write_playlist(std::ostream &out, const std::string &sample, bool large, DemoArt &art)
{
    out << "#EXTM3U x-tvg-url=\"" << kGuide << "\"\n";
    for (int i = 0; i < kChannels; ++i)
        out << "#EXTINF:-1 tvg-id=\"demo" << i << "\" tvg-logo=\"" << art.add("logo", i)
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
            out << "#EXTINF:-1 tvg-logo=\"" << art.add("poster", id) << "\" group-title=\""
                << (id % 2 != 0 ? "Drama" : "Family") << "\"," << name
                << "\nhttps://stream.example.invalid/movie/u/p/" << id << ".mp4\n";
            ++id;
        }
    // One film twice, in two categories: the Version menu.
    for (const char *group : {"Drama", "Ultra HD"})
        out << "#EXTINF:-1 tvg-logo=\"" << art.add("poster", id) << "\" group-title=\"" << group
            << "\",Lantern Bay (2024)\nhttps://stream.example.invalid/movie/u/p/" << id++
            << ".mp4\n";
    for (const char *show : {"Our Changing Planet", "The Night Shift", "Small Town Stories"})
        for (int season = 1; season <= 2; ++season)
            for (int episode = 1; episode <= 6; ++episode)
                out << "#EXTINF:-1 tvg-logo=\"" << art.add("still", id + 1)
                    << "\" group-title=\"Documentaries\"," << show << " S0" << season << "E0"
                    << episode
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

bool parse_art_mode(const std::string &text, ArtMode *mode)
{
    const std::pair<const char *, ArtMode> names[] = {{"loaded", ArtMode::loaded},
                                                      {"slow", ArtMode::slow},
                                                      {"missing", ArtMode::missing},
                                                      {"mixed", ArtMode::mixed}};
    for (const auto &[name, value] : names)
        if (text == name)
        {
            *mode = value;
            return true;
        }
    return false;
}

bool prepare_demo(const std::string &folder, const std::string &sample_playlist,
                  const std::string &logo, bool large, ArtMode art_mode)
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
    host::reset();
    DemoArt art(folder, art_mode);
    save(playlist,
         [&](std::ostream &out) { ok = write_playlist(out, sample_playlist, large, art) && ok; });
    save(guide, write_guide);

    // An address with no answer of its own gets the playlist: any list one adds works. Each
    // answer waits LIVE_DELAY_MS, so the waits can be seen.
    host::set_network(true, playlist, live_delay_ms());
    host::set_network_response(kGuide, guide);
    host::set_network_response(kLogo, logo);
    ok = ok && art.ok();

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
             R"JSON("stream_icon":")JSON" +
                 art.add("poster", 110) + R"JSON("},)JSON"
             R"JSON({"stream_id":11,"name":"Midnight on the coast (2026)",)JSON"
             R"JSON("container_extension":"mkv","category_id":2},)JSON"
             R"JSON({"stream_id":12,"name":"The little astronomer",)JSON"
             R"JSON("container_extension":"mp4","category_id":3}])JSON");
    response("get_series_categories", R"([{"category_id":4,"category_name":"Documentaries"}])");
    response("get_series", R"([{"series_id":20,"name":"Our changing planet","category_id":4,)"
                           R"("cover":")" + art.add("poster", 120) + R"("}])");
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
