// ProsperoTV - The live preview's invented sources: channels, a guide, films and series.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>

namespace live
{

// Writes the demo's files to `folder` and gives them to the stand-in network, which answers
// every address with them: nothing here reaches the internet. The programme guide is made around
// the present time, so this runs at each start. `large` adds 55,000 channels and 55,000 movies.
// --art: how the demo's pictures answer. loaded: every one at once; slow: each after 2.5 s;
// missing: none (404); mixed: by item, posters, odd shapes, low resolutions, logos on plates,
// opaque logos, missing and slow ones side by side.
enum class ArtMode
{
    loaded,
    slow,
    missing,
    mixed,
};
bool parse_art_mode(const std::string &text, ArtMode *mode);
bool prepare_demo(const std::string &folder, const std::string &sample_playlist,
                  const std::string &logo, bool large = false, ArtMode art = ArtMode::loaded);
// Adds the playlist and the account to a data folder that has no sources yet.
bool add_demo_sources(const std::string &data_dir);
// --slow-sources: two more saved playlists, their catalogs already on disk, for a
// search across four sources.
bool add_slow_sources(const std::string &data_dir, const std::string &folder);

} // namespace live
