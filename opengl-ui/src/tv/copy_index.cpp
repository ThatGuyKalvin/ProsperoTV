// ProsperoTV - One live channel's copies across sources: the index and the groups.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/copy_index.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

namespace ptv
{

static_assert(sizeof(CopyIndex::Entry) == 12);

namespace
{

// 2 words or more, or 6 characters or more (spaces aside), a lead tag kept in
// the key aside.
bool telling_name(std::string_view name, const CopyName &facts)
{
    const std::string whole = channel_copy_text(name);
    std::string_view text = whole;
    std::string lead = facts.lead;
    for (char &c : lead)
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    if (!lead.empty() && text.size() > lead.size() && text.starts_with(lead) &&
        text[lead.size()] == ' ')
        text.remove_prefix(lead.size() + 1);
    std::size_t words = 0;
    std::size_t characters = 0;
    bool in_word = false;
    for (const char c : text)
    {
        if (c == ' ')
        {
            in_word = false;
            continue;
        }
        words += !in_word;
        in_word = true;
        characters += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    }
    return words >= 2 || characters >= 6;
}

auto place(const CopyChannel &channel)
{
    return std::make_tuple(channel.source, channel.row);
}

} // namespace

void CopyIndex::reserve(std::size_t channels)
{
    entries_.reserve(channels);
}

bool CopyIndex::add(std::uint32_t row, const CopyKey &copy, std::string_view name)
{
    return add(row, copy, channel_copy_name(name));
}

bool CopyIndex::add(std::uint32_t row, const CopyKey &copy, const CopyName &facts)
{
    if (copy.lone || facts.timeshift)
        return false;
    entries_.push_back({static_cast<std::uint32_t>(copy.key),
                        static_cast<std::uint32_t>(copy.key >> 32), row});
    return true;
}

void CopyIndex::finish()
{
    std::sort(entries_.begin(), entries_.end(), [](const Entry &a, const Entry &b)
              { return std::make_pair(a.key(), a.row) < std::make_pair(b.key(), b.row); });
    if (entries_.capacity() > entries_.size()) // shrink_to_fit() does nothing without exceptions
        entries_ = std::vector<Entry>(entries_.begin(), entries_.end());
}

std::span<const CopyIndex::Entry> CopyIndex::find(std::uint64_t key) const
{
    const auto range = std::equal_range(
        entries_.begin(), entries_.end(), Entry{static_cast<std::uint32_t>(key),
                                                static_cast<std::uint32_t>(key >> 32), 0},
        [](const Entry &a, const Entry &b) { return a.key() < b.key(); });
    return {range.first, range.second};
}

void PrefixEvidence::count(std::string_view name, std::string_view tvg_id)
{
    count(channel_copy_name(name), tvg_country(tvg_id));
}

void PrefixEvidence::count(const CopyName &facts, std::string_view tvg_country)
{
    if (facts.lead.empty() || facts.readings.empty() || tvg_country.empty())
        return;
    auto at = std::lower_bound(tallies_.begin(), tallies_.end(), facts.lead,
                               [](const Tally &t, std::string_view lead) { return t.lead < lead; });
    if (at == tallies_.end() || at->lead != facts.lead)
        at = tallies_.insert(at, Tally{facts.lead, facts.readings});
    ++at->with_country;
    for (std::size_t i = 0, r = 0; r + 2 <= at->readings.size() && i < kMaxLeadReadings; ++i, r += 3)
        if (at->readings.compare(r, 2, tvg_country) == 0)
            ++at->agree[i];
}

std::optional<std::string> PrefixEvidence::reading(std::string_view lead) const
{
    const auto at = std::lower_bound(tallies_.begin(), tallies_.end(), lead,
                                     [](const Tally &t, std::string_view l) { return t.lead < l; });
    if (at == tallies_.end() || at->lead != lead || at->with_country < kEvidenceChannels)
        return std::nullopt;
    for (std::size_t i = 0, r = 0; r + 2 <= at->readings.size() && i < kMaxLeadReadings; ++i, r += 3)
        if (std::uint64_t{at->agree[i]} * 100 >= std::uint64_t{kEvidencePercent} * at->with_country)
            return at->readings.substr(r, 2);
    return std::string();
}

std::string copy_country(const CopyChannel &channel, const CopyName &facts,
                         const PrefixEvidence *evidence)
{
    std::string own = tvg_country(channel.tvg_id);
    if (!own.empty())
        return own;
    if (evidence != nullptr && !facts.lead.empty())
        if (std::optional<std::string> read = evidence->reading(facts.lead))
            return std::move(*read);
    return channel.copy.country;
}

std::vector<CopySet> copy_sets(std::span<const CopyChannel> channels,
                               std::span<const PrefixEvidence> evidence, CopyRules rules)
{
    std::vector<CopyItem> bucket;
    std::vector<std::uint32_t> of; // bucket index -> channel index
    std::vector<CopyName> parsed;  // for channels without facts, by bucket index
    std::vector<const CopyName *> facts_of;
    bucket.reserve(channels.size());
    of.reserve(channels.size());
    for (std::uint32_t at = 0; at < channels.size(); ++at)
    {
        const CopyChannel &channel = channels[at];
        if (channel.copy.lone)
            continue;
        CopyName own;
        if (channel.facts == nullptr)
            own = channel_copy_name(channel.name);
        const CopyName &facts = channel.facts != nullptr ? *channel.facts : own;
        if (facts.timeshift)
            continue;
        CopyItem item{channel.copy, channel.source, channel.tvg_id};
        item.copy.country = copy_country(
            channel, facts, channel.source < evidence.size() ? &evidence[channel.source] : nullptr);
        bucket.push_back(std::move(item));
        of.push_back(at);
        parsed.push_back(channel.facts != nullptr ? CopyName{} : std::move(own));
        facts_of.push_back(channel.facts);
    }
    std::vector<CopySet> sets;
    const auto keep = [&](CopySet set)
    {
        if (set.members.size() < 2)
            return;
        order_copies(set, channels);
        sets.push_back(std::move(set));
    };
    for (const CopyGroup &group : copy_groups(bucket))
    {
        CopySet set{group.key, group.country, {}};
        CopySet rest{group.key, {}, {}};
        std::vector<std::string> ids; // the known members' tvg-ids
        if (rules.guard_unknowns && !group.country.empty())
            for (const std::uint32_t member : group.members)
                if (!bucket[member].copy.country.empty())
                    if (std::string id = lowered_tvg_id(bucket[member].tvg_id); !id.empty())
                        ids.push_back(std::move(id));
        for (const std::uint32_t member : group.members)
        {
            const std::uint32_t channel = of[member];
            const bool joined = !group.country.empty() && bucket[member].copy.country.empty();
            if (rules.guard_unknowns && joined && !telling_name(channels[channel].name, facts_of[member] != nullptr ? *facts_of[member]
                                                                                   : parsed[member]) &&
                std::find(ids.begin(), ids.end(), lowered_tvg_id(bucket[member].tvg_id)) == ids.end())
                rest.members.push_back(channel);
            else
                set.members.push_back(channel);
        }
        keep(std::move(set));
        keep(std::move(rest));
    }
    const auto rank = [&](const CopySet &set)
    {
        return std::make_tuple(set.key, set.country.empty(), std::string_view(set.country),
                               place(channels[set.members.front()]));
    };
    std::sort(sets.begin(), sets.end(),
              [&](const CopySet &a, const CopySet &b) { return rank(a) < rank(b); });
    return sets;
}

void order_copies(CopySet &set, std::span<const CopyChannel> channels,
                  std::optional<std::uint32_t> chosen)
{
    std::sort(set.members.begin(), set.members.end(),
              [&](std::uint32_t a, std::uint32_t b)
              {
                  return std::make_tuple(a != chosen, place(channels[a]), a) <
                         std::make_tuple(b != chosen, place(channels[b]), b);
              });
}

} // namespace ptv
