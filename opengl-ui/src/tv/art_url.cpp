// ProsperoTV - Which address to ask for a picture, by where it is shown.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_url.hpp"

namespace ptv
{
namespace
{
constexpr std::string_view kTmdbHost = "image.tmdb.org";
constexpr std::string_view kTmdbPath = "/t/p/";

bool same_ascii(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i]))
            return false;
    }
    return true;
}
bool size_name(std::string_view size)
{
    if (size.empty())
        return false;
    for (const char c : size)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    return true;
}
// The parts around the size of a TMDB image address: "<scheme>://<host>/t/p/" and
// "/<file>[?...]". False for any other address.
bool split_tmdb(std::string_view url, std::string_view *head, std::string_view *tail)
{
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos)
        return false;
    const auto scheme = url.substr(0, scheme_end);
    if (!same_ascii(scheme, "https") && !same_ascii(scheme, "http"))
        return false;
    const auto host_begin = scheme_end + 3;
    const auto host_end = url.find('/', host_begin);
    if (host_end == std::string_view::npos ||
        !same_ascii(url.substr(host_begin, host_end - host_begin), kTmdbHost) ||
        url.compare(host_end, kTmdbPath.size(), kTmdbPath) != 0)
        return false;
    const auto size_begin = host_end + kTmdbPath.size();
    const auto size_end = url.find('/', size_begin);
    if (size_end == std::string_view::npos ||
        !size_name(url.substr(size_begin, size_end - size_begin)))
        return false;
    const auto file_end = url.find_first_of("?#", size_end);
    const auto file =
        url.substr(size_end + 1, file_end == std::string_view::npos ? std::string_view::npos
                                                                    : file_end - size_end - 1);
    if (file.empty() || file.find('/') != std::string_view::npos)
        return false;
    *head = url.substr(0, size_begin);
    *tail = url.substr(size_end);
    return true;
}
// The width of a "w<digits>" size; 0 for any other.
unsigned width(std::string_view size)
{
    if (size.size() < 2 || size.size() > 6 || size[0] != 'w')
        return 0;
    unsigned value = 0;
    for (const char c : size.substr(1))
    {
        if (c < '0' || c > '9')
            return 0;
        value = value * 10 + unsigned(c - '0');
    }
    return value;
}
// A size already narrower than the role's is kept.
std::string at_size(std::string_view url, std::string_view size)
{
    std::string_view head, tail;
    if (size.empty() || !split_tmdb(url, &head, &tail))
        return std::string(url);
    const auto from = width(url.substr(head.size(), url.size() - head.size() - tail.size()));
    if (from != 0 && from < width(size))
        return std::string(url);
    std::string result;
    result.reserve(head.size() + size.size() + tail.size());
    result.append(head).append(size).append(tail);
    return result;
}
} // namespace

std::string_view tmdb_size(ArtRole role)
{
    switch (role)
    {
    case ArtRole::poster:
        return "w342";
    case ArtRole::still:
        return "w300";
    case ArtRole::still_header:
        return "w780"; // 3l: "original", with the scaled decode and an art_smaller_url retry
    case ArtRole::backdrop:
        return "w780";
    case ArtRole::logo:
        break;
    }
    return {};
}

std::string art_fetch_url(std::string_view url, ArtRole role)
{
    return at_size(url, tmdb_size(role));
}

std::string art_smaller_url(std::string_view url, ArtRole role)
{
    std::string_view head, tail;
    if (role != ArtRole::still_header || !split_tmdb(url, &head, &tail))
        return {};
    return at_size(url, tmdb_size(ArtRole::still));
}
} // namespace ptv
