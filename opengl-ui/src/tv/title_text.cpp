// ProsperoTV - The app's own words in a channel's or episode's record, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/title_text.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_keys.hpp"
#include "tv/vod.hpp"
#include <charconv>

namespace ptv
{
namespace
{
// Digits as the app writes them, at the start of text and taken from it; 0 for anything else.
unsigned take_number(std::string_view &text)
{
    unsigned number = 0;
    const auto read = std::from_chars(text.data(), text.data() + text.size(), number);
    if (read.ec != std::errc{} || text.starts_with('0'))
        return 0;
    text.remove_prefix(static_cast<std::size_t>(read.ptr - text.data()));
    return number;
}
// "Episode N · Title", worded; empty when the text is not that.
std::string episode(std::string_view name)
{
    if (!name.starts_with(saved::kEpisode))
        return {};
    name.remove_prefix(saved::kEpisode.size());
    const auto number = take_number(name);
    if (!number || !name.starts_with(saved::kAfterEpisode))
        return {};
    return locale::fill(
        tr("Episode %s · %s"),
        {std::to_string(number), std::string(name.substr(saved::kAfterEpisode.size()))});
}
std::string season(unsigned number)
{
    return locale::fill(tr("Season %s"), {std::to_string(number)});
}
} // namespace

std::string channel_text(const iptv::ChannelView &channel, std::vector<std::string> *notes)
{
    return has_name(channel) ? display_name(channel, notes) : tr("Unnamed channel");
}
std::string category_text(const iptv::ChannelView &channel)
{
    return first_value(channel.group_title).empty() ? tr("Uncategorized") : category_of(channel);
}
std::string place_text(const iptv::ChannelView &channel)
{
    auto line = place_line(channel);
    if (first_value(channel.tvg_country).empty())
        line.replace(0, kWorld.size(), tr("World"));
    return line;
}

std::string group_text(std::string_view id, std::string_view group)
{
    return account_title(id) && group == saved::kOtherGroup ? std::string(tr("Other"))
                                                            : std::string(group);
}

std::string season_text(const iptv::ChannelView &item)
{
    const auto number = item.source_line / kEpisodesPerSeason;
    return account_episode(item.id, item.tvg_id) && item.group_title == saved::season_name(number)
               ? season(number)
               : std::string{};
}
std::string episode_text(const iptv::ChannelView &item)
{
    const auto number = item.source_line % kEpisodesPerSeason;
    auto text = account_episode(item.id, item.tvg_id) && number &&
                        item.name.starts_with(saved::episode_name(number, {}))
                    ? episode(item.name)
                    : std::string{};
    return text.empty() ? std::string(item.name) : text;
}
std::string saved_episode_text(const std::string &name, bool numbered)
{
    if (!numbered)
        return name;
    if (auto text = episode(name); !text.empty())
        return text;
    for (auto at = name.find(saved::kAfterShow); at != name.npos;
         at = name.find(saved::kAfterShow, at + 1))
        if (const auto text = episode(std::string_view(name).substr(at + saved::kAfterShow.size()));
            !text.empty())
            return locale::isolate(name.substr(0, at)) + std::string(saved::kAfterShow) + text;
    return name;
}
std::string saved_season_text(const std::string &group, bool numbered)
{
    std::string_view rest = group;
    if (!numbered || !rest.starts_with(saved::kSeason))
        return group;
    rest.remove_prefix(saved::kSeason.size());
    const auto number = rest == "0" ? 0 : take_number(rest);
    return group == saved::season_name(number) ? season(number) : group;
}
} // namespace ptv
