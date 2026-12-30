// ProsperoTV - Which films and series are versions of one title, across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{

// Each member is compared with at most this many: the smallest keys.
inline constexpr std::size_t kGroupCompareLimit = 64;

// What the grouping knows of one title.
struct TitleFacts
{
    std::string skey;               // the item id, vod:<fp>:<kind>:<id>
    std::string fold;               // fold_word(name)
    std::string norm;               // norm_title(name)
    std::vector<std::string> words; // match_words(name), sorted, each once
    std::int64_t tmdb = 0;          // 0: none
    int year = 0;                   // 0: unknown
    // The group an earlier pass gave a member with a TMDB id ("" when none).
    // Members that share one are one group already, and it stays their key.
    std::string known_grp;
};

TitleFacts title_facts(std::string_view skey, std::string_view name,
                       std::optional<std::int64_t> tmdb, int year);

// The guard: match_words with Jaccard >= 0.5 or one set inside the other,
// or both years known and at most one apart.
bool similar(const TitleFacts &a, const TitleFacts &b);
// The edge: both with a TMDB id, the same id and similar(); else the same
// norm_title. Not transitive; assign_groups() makes groups that are.
bool same_version(const TitleFacts &a, const TitleFacts &b);

// One candidate cluster of one kind: the titles with one TMDB id, or one
// norm_title bucket. Sorted by skey in place.
struct GroupInput
{
    std::vector<TitleFacts> members;
    std::size_t comparisons = 0; // out: similar() calls made
};

// Views into GroupInput's members, valid while it is unchanged.
struct GroupOut
{
    std::string_view skey;
    std::string_view grp;  // the smallest known_grp, else the smallest skey
    std::string_view head; // the member with the smallest (fold, skey)
    std::uint32_t size = 1;
};

// Connected components over these edges (union-find), one row per member in
// skey order. None of it depends on the order members came in.
// - Titled members: same_version() with the kGroupCompareLimit smallest skeys.
// - Members without an id and the same norm are one group. They join the
//   group of the smallest-grp titled member of that norm, unless the titled
//   members of that norm carry more than one TMDB id.
// Two different known_grp groups are never joined, even through others.
// With known_grp set, `head` covers this cluster's members only.
std::vector<GroupOut> assign_groups(GroupInput &in);

} // namespace ptv
