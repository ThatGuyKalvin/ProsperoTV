// ProsperoTV - One live channel's copies across sources: the index and the groups.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/channel_copy.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{

// One source's channels by copy key, 12 bytes each. Lone rows (copy.lone, not
// key 0) and timeshifted feeds are copies of nothing and are left out.
class CopyIndex
{
  public:
    struct Entry
    {
        std::uint32_t low = 0, high = 0; // the key, in halves: 12 bytes, not 16
        std::uint32_t row = 0;           // the channel's place in its source's list
        std::uint64_t key() const { return (std::uint64_t{high} << 32) | low; }
    };

    void reserve(std::size_t channels);
    // False when the channel is left out. `facts` from channel_copy_key()'s
    // parse saves parsing the name again.
    bool add(std::uint32_t row, const CopyKey &copy, std::string_view name);
    bool add(std::uint32_t row, const CopyKey &copy, const CopyName &facts);
    // Sorts and trims; call once after the last add().
    void finish();
    // The rows with this key, by row.
    std::span<const Entry> find(std::uint64_t key) const;
    std::size_t size() const { return entries_.size(); }
    std::size_t bytes() const { return entries_.capacity() * sizeof(Entry); }

  private:
    std::vector<Entry> entries_;
};

// What one source's tvg-ids say its name prefixes mean. For each prefix with at
// least kEvidenceChannels channels whose tvg-id gives a country, the prefix is
// that country when kEvidencePercent of them or more agree on one reading, and
// no country otherwise. With fewer, the static lead-tag tables decide. Only the
// country changes, never the key: a prefix the tables keep ("AR") stays in it.
// Deliberately, tvg-ids that agree with none of the readings (an AT bouquet of
// feeds with .de tvg-ids) make the prefix no country, not the tvg-ids' country.
inline constexpr std::uint32_t kEvidenceChannels = 20;
inline constexpr std::uint32_t kEvidencePercent = 80;

class PrefixEvidence
{
  public:
    // One channel of the source.
    void count(std::string_view name, std::string_view tvg_id);
    void count(const CopyName &facts, std::string_view tvg_country);
    // The prefix's country in this source ("" for none), or nullopt when the
    // evidence is too thin and the tables decide.
    std::optional<std::string> reading(std::string_view lead) const;
    std::size_t prefixes() const { return tallies_.size(); }

  private:
    struct Tally
    {
        std::string lead, readings;
        std::uint32_t with_country = 0;
        std::uint32_t agree[kMaxLeadReadings] = {};
    };
    std::vector<Tally> tallies_; // by lead
};

// One channel offered to the grouping.
struct CopyChannel
{
    CopyKey copy;
    std::uint32_t source = 0; // its source's place in source order
    std::uint32_t row = 0;    // the provider's position in that source
    std::string_view name;
    std::string_view tvg_id;
    const CopyName *facts = nullptr; // channel_copy_name(name), if parsed already
};

struct CopyRules
{
    // An unknown-country copy joins a known-country group only with a name of
    // 2 words or more or 6 characters or more, a lead tag kept in the key
    // ("AR: ") aside, or a tvg-id one of the known members has (ASCII case aside).
    bool guard_unknowns = true;
};

// The channel's country: its tvg-id's, else its prefix's by the source's
// evidence (null: none), else the tables' (copy.country).
std::string copy_country(const CopyChannel &channel, const CopyName &facts,
                         const PrefixEvidence *evidence);

struct CopySet
{
    std::uint64_t key = 0;
    std::string country;                // "" for the unknowns' group
    std::vector<std::uint32_t> members; // indices into the channels, in play order
};

// The copy groups of 2 channels or more, built through copy_groups(): never by
// key equality or union-find, since same_copy() is not transitive. Countries
// are copy_country()'s, with `evidence` indexed by CopyChannel::source (missing:
// none). Lone and timeshifted channels are in none. Members by source order,
// then provider position; sets by key, then country (the unknowns last), then
// their first member. Neither the sets nor their order depend on the order of
// `channels`. A weak key can give two sets of one (key, ""), one per source
// (copy_groups()); a copy_choice keyed on (key, country) cannot tell them apart.
std::vector<CopySet> copy_sets(std::span<const CopyChannel> channels,
                               std::span<const PrefixEvidence> evidence = {},
                               CopyRules rules = {});

// Play order: the copy last chosen first (an index into the channels; ignored
// when not a member), then source order, then provider position.
void order_copies(CopySet &set, std::span<const CopyChannel> channels,
                  std::optional<std::uint32_t> chosen = std::nullopt);

} // namespace ptv
