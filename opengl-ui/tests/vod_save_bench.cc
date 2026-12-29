// ProsperoTV - Opt-in benchmark: file access and time to save a large on-demand list.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
//
// usage: tools/bench-vod-save.sh [folder]
#include "io_vfs.hpp"
#include "iptv_store.h"
#include "tv/vod.hpp"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

namespace
{
std::uint64_t now_ms()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}
struct List
{
    iptv::Catalog catalog;
    ptv::VodMetadata metadata;
};
// The shape a provider sends: films carry a rating, shows also a plot, cast and genre.
List make(unsigned titles, bool shows)
{
    List list;
    list.catalog.source_id = 0x1234567890abcdefull;
    for (unsigned i = 0; i < titles; ++i)
    {
        const auto number = std::to_string(100000 + i);
        iptv::Channel item;
        item.source_id = list.catalog.source_id;
        item.id =
            "xtream-1311768467294899695-" + std::string(shows ? "series-" : "movie-") + number;
        item.tvg_id = number;
        item.name = "Synthetic title " + number + " (2020)";
        item.url = "http://provider.invalid:8080/movie/user1234/pass5678/" + number + ".mkv";
        item.tvg_logo = "https://image.invalid/t/p/w600_and_h900/poster" + number + ".jpg";
        item.group_title = "Group " + std::to_string(i / 500);
        item.media_kind = shows ? iptv::MediaKind::episode : iptv::MediaKind::movie;
        item.source_line = 1700000000u - i;
        ptv::VodDetails details;
        if (i % 4)
            details.rating = std::to_string(i % 10) + ".5";
        if (shows)
        {
            details.plot = std::string(200 + i % 200, 'p');
            details.cast = "Actor One, Actor Two, Actor Three";
            details.genre = "Drama / Mystery";
            details.year = "2020";
        }
        details.poster = item.tvg_logo;
        list.metadata.emplace(item.id, std::move(details));
        list.catalog.Add(item);
    }
    return list;
}
bool save(const std::string &path, const List &list)
{
#ifdef PTV_BENCH_SPLIT_SAVE // built against a tree from before the single write
    return iptv::SaveCatalog(path, list.catalog, {.allow_empty = true}) == iptv::StoreStatus::ok &&
           ptv::save_vod_metadata(path, list.metadata) &&
           ptv::save_vod_summary(path, ptv::vod_summary(list.catalog, 0));
#else
    return ptv::save_vod_list(path, list.catalog, list.metadata);
#endif
}
void line(const char *what, std::uint64_t started)
{
    const auto &c = io_vfs::counts;
    std::printf("  %-14s %6llu ms; %7llu writes %6.1f MB; %7llu reads %6.1f MB; %llu syncs\n", what,
                static_cast<unsigned long long>(now_ms() - started),
                static_cast<unsigned long long>(c.writes), static_cast<double>(c.written) / 1e6,
                static_cast<unsigned long long>(c.reads), static_cast<double>(c.read) / 1e6,
                static_cast<unsigned long long>(c.syncs));
}
bool run(const std::string &folder, unsigned titles, bool shows)
{
    const auto path = folder + (shows ? "/shows.sqlite3" : "/films.sqlite3");
    const auto list = make(titles, shows);
    std::printf("%u %s\n", titles, shows ? "shows" : "films");
    for (int round = 0; round < 3; ++round)
    {
        io_vfs::Scope io;
        const auto started = now_ms();
        if (!save(path, list))
            return false;
        line(round ? "save again" : "first save", started);
    }
    std::printf("  file %.1f MB\n", static_cast<double>(std::filesystem::file_size(path)) / 1e6);
    {
        io_vfs::Scope io;
        const auto started = now_ms();
        iptv::Catalog catalog;
        if (iptv::LoadCatalog(path, &catalog, {.quick_check = false}) != iptv::StoreStatus::ok ||
            ptv::load_vod_metadata(path, catalog).size() != titles)
            return false;
        line("load", started);
    }
    {
        io_vfs::Scope io;
        const auto started = now_ms();
        const std::string id(list.catalog[titles / 2].id);
        auto details = list.metadata.at(id);
        details.complete = true;
#ifdef PTV_BENCH_SPLIT_SAVE
        auto all = list.metadata;
        all[id] = details;
        const bool ok = ptv::save_vod_metadata(path, all);
#else
        const bool ok = ptv::save_vod_metadata(path, {{id, details}}, titles / 2);
#endif
        if (!ok)
            return false;
        line("one title", started);
    }
    std::filesystem::remove(path);
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    const std::string folder = argc > 1 ? argv[1] : "/tmp";
    if (run(folder, 200000, false) && run(folder, 46000, true))
        return 0;
    std::fprintf(stderr, "a save or load failed\n");
    return 1;
}
