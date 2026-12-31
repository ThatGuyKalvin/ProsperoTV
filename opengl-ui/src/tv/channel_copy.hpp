// ProsperoTV - The key that finds one live channel's copies across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/channel_text.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{

struct CopyKey
{
    std::uint64_t key = 0;
    Quality quality = kQualityAny;
    std::string country; // two small letters ("uk"), or "" when unknown
    // 2 characters or fewer, or digits only, before the timeshift: matched
    // across sources only by equal tvg-ids or one known country (copy_groups()).
    bool weak = false;
    // A divider or category header ("#####", "## News ##"): key 0, a copy of
    // nothing, always a group of its own.
    bool lone = false;
};

// In this order:
// 1. Leading and trailing quality tags (HD, FHD, UHD, 4K, SD; bare or in
//    brackets, also after a no-break space) become `quality`, never part of
//    the key.
// 2. kProviderTags are taken out in brackets or pipes ("[VIP]", "|RAW|"), and
//    bare at the end (" RAW", decorative letters too). Codecs ("HEVC", "x265"),
//    sizes ("(1080p)"), frame rates ("60FPS") and status notes ("[Not 24/7]")
//    are taken out anywhere.
// 3. A country prefix in any case, followed by ':', '|', '-', ']' or
//    decorative signs and a space ("UK: ", "fr | ", "[UK]", "USA: "), becomes
//    `country` ("gb" reads "uk"), never part of the key. Not all capitals, a
//    '-' needs a space after it ("Al-Xyz" stays). The lead-tag tables decide:
//    pure countries (UK, USA, CA) and language-and-country codes (DE, FR) are
//    countries; languages (EN, AR, TM, KN), regions (EX, AF), platforms,
//    topics and packages (TV, MU, VIP) never are, and stay, their separator a
//    space; ambiguous codes (IS, SA) leave the key too, a country only when
//    the tvg-id's country is one of their readings. Any other ISO 3166-1 code
//    is a country.
// 4. A timeshift ("+1", "+24") or a trailing '+', read after the tags, stays
//    as " +1" or " +".
// 5. Folded, punctuation as spaces, spaces collapsed.
// The text the key hashes.
std::string channel_copy_text(std::string_view name, Quality *quality = nullptr,
                              std::string *country = nullptr);
// What the copy index (copy_index.hpp) reads from a name besides its key.
struct CopyName
{
    // The tag of a leading country prefix's shape in capitals ("UK", "AR"),
    // whether or not the tables read it as a country; "" when none.
    std::string lead;
    // The countries `lead` can mean, as the lead-tag tables give them ("sa za"),
    // else its own ISO code ("ar"), else "".
    std::string readings;
    // " +1", " +24". Not a bare '+', not after digits only ("1+1"), not an age
    // tag ("+18"); the key text keeps all of them.
    bool timeshift = false;
};
// A lead tag has at most this many readings.
inline constexpr std::size_t kMaxLeadReadings = 4;
CopyName channel_copy_name(std::string_view name);
// The country code a tvg-id ends with ("harbour.uk", "harbour.uk@East"), or "".
// Codes used as generic domains (.tv, .co, .me, .io, ...) give none.
std::string tvg_country(std::string_view tvg_id);
// channel_copy_text() hashed with FNV-1a 64, StableId's constants. `country`
// is the tvg-id's suffix, else the name's prefix; it is not hashed, since
// sources write tvg-ids their own way.
// `facts`, when given, gets channel_copy_name()'s result from the same parse.
CopyKey channel_copy_key(std::string_view name, std::string_view tvg_id = {},
                         CopyName *facts = nullptr);
// A tvg-id as copies compare them: trimmed, ASCII letters in lower case.
std::string lowered_tvg_id(std::string_view tvg_id);
// Copies of one channel: equal keys, unless both countries are known and
// differ; never a lone key. Weak keys are not checked here: copy_groups()
// splits them. For one pair only: it is not transitive (uk ~ unknown ~ us),
// so grouping MUST go through copy_groups(), never key equality or
// union-find over same_copy().
bool same_copy(const CopyKey &a, const CopyKey &b);

struct CopyItem
{
    CopyKey copy;
    std::uint32_t source = 0; // the channel's source
    std::string_view tvg_id;  // as the source wrote it, or empty
};

struct CopyGroup
{
    std::uint64_t key = 0;
    std::string country;                // "" for the unknowns' own group
    std::vector<std::uint32_t> members; // indices into the bucket, ascending
};

// Groups of copies, per key: one group per known country; the unknowns join
// it when the key has exactly one known country, else form their own group.
// A weak key is first split by source, parts joined by equal tvg-ids (ASCII
// case aside) or one known country, each part grouped as above, parts by
// smallest source. Each lone item is a group of its own, first in its key.
// Ordered by key, then country, the unknowns' group last: the partition and
// the order do not depend on the bucket's order.
std::vector<CopyGroup> copy_groups(const std::vector<CopyItem> &bucket);

// A digest of every table the copy key uses (tags, countries, lead tags).
std::uint64_t copy_tables_fingerprint();

} // namespace ptv
