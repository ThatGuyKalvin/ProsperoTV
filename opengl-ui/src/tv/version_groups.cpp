// ProsperoTV - Which films and series are versions of one title, across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/version_groups.hpp"

#include "tv/title_keys.hpp"

#include <algorithm>
#include <numeric>
#include <utility>
#include <tuple>

namespace ptv
{

namespace
{

class Components
{
  public:
    explicit Components(const std::vector<TitleFacts> &members)
        : parent_(members.size()), known_(members.size())
    {
        std::iota(parent_.begin(), parent_.end(), 0u);
        for (std::size_t at = 0; at < members.size(); ++at)
            known_[at] = members[at].known_grp;
    }

    std::uint32_t find(std::uint32_t at)
    {
        while (parent_[at] != at)
        {
            parent_[at] = parent_[parent_[at]];
            at = parent_[at];
        }
        return at;
    }

    // The smaller index stays the root. Two different known groups are never
    // joined, whatever links them.
    void unite(std::uint32_t a, std::uint32_t b)
    {
        a = find(a);
        b = find(b);
        if (a == b || (!known_[a].empty() && !known_[b].empty() && known_[a] != known_[b]))
            return;
        if (b < a)
            std::swap(a, b);
        parent_[b] = a;
        if (known_[a].empty())
            known_[a] = known_[b];
    }

  private:
    std::vector<std::uint32_t> parent_;
    std::vector<std::string_view> known_; // per root
};

// Per root: the smallest known_grp, else the smallest skey (members are in skey order).
std::vector<std::string_view> group_keys(const std::vector<TitleFacts> &members,
                                         Components &components)
{
    std::vector<std::string_view> keys(members.size());
    std::vector<bool> known(members.size(), false);
    for (std::uint32_t at = 0; at < members.size(); ++at)
    {
        const std::uint32_t root = components.find(at);
        const std::string_view grp = members[at].known_grp;
        if (!grp.empty() && (!known[root] || grp < keys[root]))
        {
            keys[root] = grp;
            known[root] = true;
        }
        else if (!known[root] && root == at)
            keys[root] = members[at].skey;
    }
    return keys;
}

} // namespace

TitleFacts title_facts(std::string_view skey, std::string_view name,
                       std::optional<std::int64_t> tmdb, int year)
{
    TitleFacts facts;
    facts.skey = skey;
    facts.fold = fold_word(name);
    facts.norm = norm_title(name);
    facts.words = match_words(name);
    std::sort(facts.words.begin(), facts.words.end());
    facts.tmdb = tmdb.value_or(0);
    facts.year = year > 0 ? year : 0;
    return facts;
}

bool similar(const TitleFacts &a, const TitleFacts &b)
{
    if (a.year > 0 && b.year > 0 && a.year - b.year >= -1 && a.year - b.year <= 1)
        return true; // within a year: release dates differ by country
    if (a.words.empty() || b.words.empty())
        return false;
    std::size_t common = 0;
    for (auto x = a.words.begin(), y = b.words.begin(); x != a.words.end() && y != b.words.end();)
    {
        if (*x < *y)
            ++x;
        else if (*y < *x)
            ++y;
        else
        {
            ++common;
            ++x;
            ++y;
        }
    }
    const std::size_t either = a.words.size() + b.words.size() - common;
    return common == a.words.size() || common == b.words.size() || 2 * common >= either;
}

bool same_version(const TitleFacts &a, const TitleFacts &b)
{
    if (a.tmdb > 0 && b.tmdb > 0)
        return a.tmdb == b.tmdb && similar(a, b);
    return !a.norm.empty() && a.norm == b.norm;
}

std::vector<GroupOut> assign_groups(GroupInput &in)
{
    auto &members = in.members;
    std::sort(members.begin(), members.end(),
              [](const TitleFacts &a, const TitleFacts &b)
              {
                  return std::tie(a.skey, a.fold, a.norm, a.tmdb, a.year, a.known_grp, a.words) <
                         std::tie(b.skey, b.fold, b.norm, b.tmdb, b.year, b.known_grp, b.words);
              });
    const auto count = static_cast<std::uint32_t>(members.size());
    Components components(members);
    in.comparisons = 0;

    // Members an earlier pass put in one group.
    std::vector<std::uint32_t> order(count);
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b)
              { return std::tie(members[a].known_grp, a) < std::tie(members[b].known_grp, b); });
    for (std::uint32_t at = 1; at < count; ++at)
    {
        const TitleFacts &prev = members[order[at - 1]];
        if (!prev.known_grp.empty() && prev.known_grp == members[order[at]].known_grp)
            components.unite(order[at - 1], order[at]);
    }

    // Titled members, each against the smallest keys only.
    for (std::uint32_t at = 0; at < count; ++at)
    {
        const TitleFacts &member = members[at];
        if (member.tmdb <= 0)
            continue;
        const std::uint32_t limit =
            std::min<std::uint32_t>(at, static_cast<std::uint32_t>(kGroupCompareLimit));
        for (std::uint32_t other = 0; other < limit; ++other)
        {
            const TitleFacts &with = members[other];
            if (with.tmdb != member.tmdb || (!with.known_grp.empty() && !member.known_grp.empty()))
                continue;
            ++in.comparisons;
            if (similar(member, with))
                components.unite(at, other);
        }
    }

    // Members without an id, by norm.
    const std::vector<std::string_view> titled_keys = group_keys(members, components);
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b)
              { return std::tie(members[a].norm, a) < std::tie(members[b].norm, b); });
    for (std::uint32_t start = 0; start < count;)
    {
        std::uint32_t end = start;
        while (end < count && members[order[end]].norm == members[order[start]].norm)
            ++end;
        if (!members[order[start]].norm.empty())
        {
            std::uint32_t untitled = count;
            std::uint32_t titled = count;
            std::int64_t id = 0;
            bool one_id = true;
            for (std::uint32_t at = start; at < end; ++at)
            {
                const std::uint32_t member = order[at];
                if (members[member].tmdb <= 0)
                {
                    if (untitled < count)
                        components.unite(untitled, member);
                    untitled = std::min(untitled, member);
                    continue;
                }
                one_id = one_id && (id == 0 || id == members[member].tmdb);
                id = members[member].tmdb;
                if (titled == count ||
                    titled_keys[components.find(member)] < titled_keys[components.find(titled)])
                    titled = member;
            }
            if (untitled < count && titled < count && one_id)
                components.unite(untitled, titled);
        }
        start = end;
    }

    const std::vector<std::string_view> keys = group_keys(members, components);
    std::vector<std::uint32_t> heads(count);
    std::vector<std::uint32_t> sizes(count, 0);
    for (std::uint32_t at = 0; at < count; ++at)
    {
        const std::uint32_t root = components.find(at);
        if (sizes[root]++ == 0 ||
            std::tie(members[at].fold, members[at].skey) <
                std::tie(members[heads[root]].fold, members[heads[root]].skey))
            heads[root] = at;
    }
    std::vector<GroupOut> out;
    out.reserve(count);
    for (std::uint32_t at = 0; at < count; ++at)
    {
        const std::uint32_t root = components.find(at);
        out.push_back({members[at].skey, keys[root], members[heads[root]].skey, sizes[root]});
    }
    return out;
}

} // namespace ptv
