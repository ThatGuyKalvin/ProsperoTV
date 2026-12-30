// ProsperoTV - The app's own words in a channel's or episode's record, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/channel_text.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{
// display_name(), category_of() and place_line(), worded where the provider says nothing. Those
// stay English: the lists are sorted by them.
std::string channel_text(const iptv::ChannelView &channel,
                         std::vector<std::string> *notes = nullptr);
std::string category_text(const iptv::ChannelView &channel);
std::string place_text(const iptv::ChannelView &channel);

// An on-demand title's group, "Other" worded for an account's. The list does not say whether that
// was the app's or a category the provider calls so.
std::string group_text(std::string_view id, std::string_view group);

// An account's episode: its season, worded; empty when the group is the provider's.
std::string season_text(const iptv::ChannelView &item);
// Its name, with the app's "Episode N" worded.
std::string episode_text(const iptv::ChannelView &item);
// The same for a saved "Show / Episode N · Title" or group, whose number is not kept beside it.
// numbered: it is an account's (account_episode() in vod.hpp).
std::string saved_episode_text(const std::string &name, bool numbered);
std::string saved_season_text(const std::string &group, bool numbered);
} // namespace ptv
