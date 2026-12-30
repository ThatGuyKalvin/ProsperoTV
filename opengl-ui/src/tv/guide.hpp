// ProsperoTV - XMLTV programmes and provider catch-up addresses.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "iptv_catalog.h"
#include "iptv_store.h"
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ptv
{
struct Programme
{
    std::int64_t start = 0, end = 0;
    std::string title, description, catchup_id;
};

// Uses UTC internally; only display strings use the console's timezone.
std::int64_t xmltv_time(std::string_view value);
std::string programme_time(std::int64_t value, bool date = false);
std::string catchup_url(const iptv::ChannelView &channel, const Programme &programme,
                        std::int64_t now, int correction_minutes = 0);

class Guide
{
  public:
    static constexpr std::size_t kMaxProgrammes = 500000;
    static constexpr std::size_t kMaxTextBytes = 128u * 1024u * 1024u;
    std::unordered_map<std::string, std::vector<Programme>> channels;
    std::uint64_t source_id = 0, saved_unix = 0;
    bool truncated = false;
    bool set_time_shift(int minutes);
    void sort();
    std::size_t count() const;
    std::span<const Programme> programmes(std::string_view channel_id) const;
    const Programme *now(std::string_view channel_id, std::int64_t time) const;
    const Programme *next(std::string_view channel_id, std::int64_t time) const;
    bool matches_now(std::string_view channel_id, std::string_view query, std::int64_t time) const;
    // Its job's points in a save: rows, every few thousand written; swap, with the new file whole,
    // false keeps the old one; swapped, before the old one is deleted.
    struct SaveSteps
    {
        std::function<void()> rows;
        std::function<bool()> swap;
        std::function<void()> swapped;
    };
    // Written beside the old file, which stays readable, then swapped in. A cancel deletes the
    // new file: nothing is rolled back.
    bool save(const std::string &path, const iptv::StoreControl *control = nullptr,
              const SaveSteps &steps = {}) const;
    // A file an older version was writing in place when it stopped (its journal is still there)
    // is not read: rolling it back takes minutes on the console. It is downloaded again.
    bool load(const std::string &path, std::uint64_t expected_source,
              const iptv::StoreControl *control = nullptr);

  private:
    int time_shift_minutes_ = 0; // Cache files always retain the original UTC times.
};

// Feed arbitrary network chunks (XML or gzip). Only channels in this catalog
// and programmes within 14 days of now are retained. No external entities.
// The live channels' names and guide ids: all a guide download needs of a catalog.
class GuideChannels
{
  public:
    struct Channel
    {
        std::string_view id, tvg_id, tvg_name, name;
    };
    GuideChannels() = default;
    explicit GuideChannels(const iptv::Catalog &catalog);
    std::size_t size() const
    {
        return ends_.size();
    }
    Channel operator[](std::size_t index) const;
    std::uint64_t source_id = 0;

  private:
    std::string text_; // in one piece: quick to copy, whatever the length of the list
    std::vector<std::array<std::uint32_t, 4>> ends_;
};
class XmltvReader
{
  public:
    XmltvReader(const GuideChannels &channels, std::int64_t now, Guide &guide,
                const std::map<std::string, std::string> &mapping = {});
    XmltvReader(const iptv::Catalog &catalog, std::int64_t now, Guide &guide,
                const std::map<std::string, std::string> &mapping = {});
    ~XmltvReader();
    XmltvReader(const XmltvReader &) = delete;
    XmltvReader &operator=(const XmltvReader &) = delete;
    bool feed(std::string_view bytes);
    bool finish();

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace ptv
