// ProsperoTV - Which address to ask for a picture, by where it is shown.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace ptv
{
// Where a picture is shown.
enum class ArtRole : std::uint8_t
{
    poster,       // a 2:3 tile
    still,        // an episode row, 16:9
    still_header, // the focused episode's details, 480x270
    backdrop,     // a detail page's backdrop, made from the poster
    logo,         // a channel logo
};

// Which pictures come first: the focused one, then what is in view, then the page ahead.
enum class ArtPriority : std::uint8_t
{
    focused,
    visible,
    prefetch,
};

// The TMDB image size for a role; empty for a logo, which is never rewritten.
std::string_view tmdb_size(ArtRole role);

// The address to fetch: a TMDB image (host exactly image.tmdb.org, path /t/p/<size>/<file>) at
// the role's size, unless its own size is already narrower; anything else as it is.
std::string art_fetch_url(std::string_view url, ArtRole role);

// The next address when the header still fails at its size: the same TMDB image at w300. A
// TMDB address does not say whether it is a still or a backdrop; both have w300 (stills: w92,
// w185, w300, original; backdrops: w300, w780, w1280, original). Empty for every other role
// and address.
std::string art_smaller_url(std::string_view url, ArtRole role);
} // namespace ptv
