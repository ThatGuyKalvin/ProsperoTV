// ProsperoTV - MPEG-DASH presentation and segment index.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace iptv::dash
{
using Time = std::int64_t;
constexpr Time second = 1000000;
constexpr std::size_t max_manifest_bytes = 8 * 1024 * 1024;
constexpr std::size_t max_index_bytes = 1024 * 1024;
constexpr unsigned max_subsegments = 512;

struct Range
{
    std::int64_t first, last; // Inclusive byte offsets
    bool operator==(const Range &) const = default;
};

struct Resource
{
    std::string url;
    std::optional<Range> range;
    std::string xml_base{};
};

struct Route
{
    std::string base;
    Time availability_offset_us = 0;
    bool complete = true;
};

enum class Kind
{
    video,
    audio,
    webvtt,
    mp4_webvtt,
    ttml,
    mp4_ttml
};
enum class Address
{
    numbered,
    timeline,
    list,
    base,
    single
};

// Never expand a repeat into a vector of URLs. Ticks stay on the MPD clock,
// including when the first or last segment straddles a Period boundary.
struct Run
{
    std::int64_t tick, duration, count, number;
    bool independent = true;
    unsigned parts = 0; // S@k override. Zero inherits the template.
};

struct Segment
{
    std::int64_t number, tick;
    Time start_us, end_us; // Clipped to the Period, half-open
    bool independent;
    // Number and tick always address the parent. Only SubNumber varies
    // inside it. A zero count denotes an ordinary segment URL.
    unsigned sub_number = 0, parts = 0;
    Time parent_start_us = 0, parent_end_us = 0;
};

struct Track
{
    Kind kind = Kind::video;
    Address address = Address::timeline;
    std::string id, adaptation_id, codec, language, label;
    std::uint32_t width = 0, height = 0, sample_rate = 0, channels = 0;
    std::uint32_t rate_numerator = 0, rate_denominator = 1;
    std::int64_t bandwidth = 0;
    bool main = false, commentary = false, protected_content = false;
    bool description = false, hearing_impaired = false, forced = false;
    unsigned adaptation_index = 0;
    bool open_ended = false;
    std::vector<Route> routes;
    Resource initialization, index;
    std::string media;
    std::shared_ptr<const std::vector<Resource>> entries;
    std::shared_ptr<const std::vector<Run>> runs;
    std::int64_t timescale = 1, presentation_offset = 0, first_number = 1;
    std::int64_t number_origin = 1, delta = 0, template_offset = 0;
    unsigned default_parts = 0, independent_cadence = 0;
    Time period_start_us = 0;
    std::optional<Time> period_end_us;

    bool subtitle() const
    {
        return kind == Kind::webvtt || kind == Kind::mp4_webvtt || ttml();
    }
    bool ttml() const
    {
        return kind == Kind::ttml || kind == Kind::mp4_ttml;
    }

    // First reference intersecting [position, limit), or the next one after a gap.
    std::optional<Segment> next(Time position, Time limit) const;
    std::optional<Time> end() const;
    Resource init(std::size_t route = 0) const;
    Resource segment(const Segment &ref, std::size_t route = 0) const;
    Resource index_resource(std::size_t route = 0) const;
    bool attach_sidx(std::span<const std::uint8_t> bytes, std::int64_t object_size);
};

struct Service
{
    std::optional<Time> target_us, min_us, max_us;
    std::optional<double> min_rate, max_rate;
};

struct Period
{
    std::string id;
    Time start_us = 0;
    std::optional<Time> end_us;
    Service service;
    std::vector<Track> tracks;
    const Track *select(Kind kind, std::string_view language = {},
                        std::int64_t max_bandwidth = 0) const;
};

struct Manifest
{
    bool dynamic = false;
    std::optional<Time> duration_us, update_us, availability_start_us, publish_us;
    std::optional<Time> window_us, delay_us, min_buffer_us;
    Service service;
    std::vector<std::string> locations;
    std::vector<Period> periods;
};

// The effective HTTP URL is the base for all relative references. Failure
// leaves the caller's last accepted snapshot intact.
bool Parse(std::string_view xml, std::string_view url, Manifest &out, std::string &error,
           const Manifest *previous = nullptr);
bool IsManifestUrl(std::string_view url);
} // namespace iptv::dash
