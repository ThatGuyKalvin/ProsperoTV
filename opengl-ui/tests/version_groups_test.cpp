// ProsperoTV - The version guard and assign_groups().
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
// Every title here is invented.
#include "tv/version_groups.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace
{

using ptv::TitleFacts;

std::string skey(int source, const std::string &id)
{
    char prefix[48];
    std::snprintf(prefix, sizeof(prefix), "vod:%016x:1:", source);
    return prefix + id;
}

TitleFacts film(int source, const std::string &id, const char *name, std::int64_t tmdb = 0,
                int year = 0)
{
    return ptv::title_facts(skey(source, id), name,
                            tmdb > 0 ? std::optional<std::int64_t>(tmdb) : std::nullopt, year);
}

bool versions(const char *a, std::int64_t a_id, int a_year, const char *b, std::int64_t b_id,
              int b_year)
{
    const TitleFacts x = film(1, "a", a, a_id, a_year);
    const TitleFacts y = film(2, "b", b, b_id, b_year);
    const bool forward = ptv::same_version(x, y);
    EXPECT_EQ(forward, ptv::same_version(y, x)) << a << " / " << b; // symmetric
    return forward;
}

struct Row
{
    std::string grp;
    std::string head;
    std::uint32_t size;
    bool operator==(const Row &) const = default;
};
using Result = std::map<std::string, Row>;

Result run(std::vector<TitleFacts> members, std::size_t *comparisons = nullptr)
{
    ptv::GroupInput in{std::move(members)};
    const std::vector<ptv::GroupOut> out = ptv::assign_groups(in);
    EXPECT_EQ(out.size(), in.members.size());
    Result result;
    for (const ptv::GroupOut &row : out)
        result[std::string(row.skey)] = {std::string(row.grp), std::string(row.head), row.size};
    if (comparisons != nullptr)
        *comparisons = in.comparisons;
    return result;
}

bool together(const Result &result, const TitleFacts &a, const TitleFacts &b)
{
    return result.at(a.skey).grp == result.at(b.skey).grp;
}

TEST(Versions, TmdbAndSimilarTitleGroup)
{
    EXPECT_TRUE(versions("Lantern Bay", 603, 0, "Lantern Bay (2019)", 603, 2019));
    EXPECT_TRUE(versions("Lantern Bay", 603, 0, "LANTERN BAY: The Return", 603, 0));
    EXPECT_TRUE(versions("Lantern Bay", 603, 2019, "Copper Fields", 603, 2019)); // the years
}

TEST(Versions, LanguagePrefixesAndTagsAreIgnoredForTheGuard)
{
    EXPECT_TRUE(versions("EN - Lantern Bay 4K", 603, 0, "FR - Lantern Bay", 603, 0));
    EXPECT_TRUE(versions("UK: Lantern Bay [4K]", 603, 0, "[DE] Lantern Bay FHD MULTI", 603, 0));
    EXPECT_TRUE(versions("|PL| Lantern Bay (2019) VOSTFR", 603, 0, "Lantern Bay", 603, 0));
    // The guard: one long title against one short one, both noisy.
    EXPECT_TRUE(versions("EN : Lantern Grove HD", 77, 0, "FR : Lantern Grove Tales Of Bay", 77, 0));
}

TEST(Versions, TmdbButUnrelatedTitleAndYearDoNotGroup)
{
    EXPECT_FALSE(versions("Lantern Bay", 603, 2019, "Copper Fields", 603, 2003));
    EXPECT_FALSE(versions("Lantern Bay", 603, 0, "Copper Fields", 603, 2003));
    EXPECT_FALSE(versions("Lantern Bay", 603, 0, "Copper Fields", 603, 0));
    EXPECT_FALSE(versions("EN - Lantern Bay", 603, 0, "EN - Copper Fields", 603, 0));
    // Same title, other id: never.
    EXPECT_FALSE(versions("Lantern Bay", 603, 2019, "Lantern Bay", 604, 2019));
}

TEST(Versions, NoIdNeedsTheExactNormalizedTitle)
{
    EXPECT_TRUE(versions("lantern  BAY", 0, 0, "LanternBay", 0, 0));
    EXPECT_TRUE(versions("Lantern Bay", 603, 0, "LANTERN BAY", 0, 0));
    EXPECT_TRUE(versions("Lantern Bay", 0, 1999, "lantern bay", 0, 2019)); // years do not count
    EXPECT_FALSE(versions("Lantern Bay", 0, 0, "Lantern Bay 2", 0, 0));
    EXPECT_FALSE(versions("EN - Lantern Bay", 0, 0, "Lantern Bay", 0, 0));
    EXPECT_FALSE(versions("Lantern Bay 4K", 0, 0, "Lantern Bay", 0, 0));
    EXPECT_FALSE(versions("Lantern Bay (2019)", 0, 2019, "Lantern Bay", 0, 2019));
    EXPECT_FALSE(versions("Lantern Bay", 603, 2019, "Lantern Bay 2", 0, 2019));
    EXPECT_FALSE(versions("", 0, 0, "", 0, 0));
    EXPECT_FALSE(versions("  ", 0, 0, "\xE2\x80\x8F", 0, 0));
}

TEST(Versions, AShortWordIsNotAPrefixWithoutASeparator)
{
    // {ox, lantern} against {lantern, grove}: Jaccard 1/3.
    EXPECT_FALSE(versions("Ox Lantern", 9, 0, "Lantern Grove", 9, 0));
    EXPECT_FALSE(versions("Ox-Lantern", 9, 0, "Lantern Grove", 9, 0));
    EXPECT_FALSE(versions("Ox (2009) Lantern", 9, 0, "Lantern Grove", 9, 0));
    // With a separator "ox" is a prefix: {lantern} inside {lantern, grove}.
    EXPECT_TRUE(versions("OX - Lantern", 9, 0, "Lantern Grove", 9, 0));
    EXPECT_TRUE(versions("[OX] Lantern", 9, 0, "Lantern Grove", 9, 0));
    EXPECT_TRUE(versions("OX | Lantern", 9, 0, "Lantern Grove", 9, 0));
    EXPECT_TRUE(versions("OX : Lantern", 9, 0, "Lantern Grove", 9, 0));
    // A colon glued to the next word is part of the title.
    EXPECT_FALSE(versions("OX:Lantern", 9, 0, "Lantern Grove", 9, 0));
    // Nor one with no space before it: "Abc: Rest" is a title.
    EXPECT_FALSE(versions("OX: Lantern", 9, 0, "Lantern Grove", 9, 0));
    // A trailing bracketed code is the prefix again.
    EXPECT_TRUE(versions("OX : Lantern (OX)", 9, 0, "Lantern Grove", 9, 0));
}

TEST(Versions, SimilarIsJaccardHalfOrContainedOrTheYear)
{
    struct Case
    {
        const char *a;
        int a_year;
        const char *b;
        int b_year;
        bool similar;
    };
    const Case cases[] = {
        {"Alder Birch", 0, "Alder Cedar", 0, false},                           // 1/3
        {"Alder Birch Cedar", 0, "Alder Birch Damson", 0, true},               // 2/4
        {"Alder Birch Cedar Damson", 0, "Alder Birch Cedar Elm Fir", 0, true}, // 3/6
        {"Alder Birch Cedar Damson", 0, "Alder Birch Elm Fir Gum", 0, false},  // 2/7
        {"Alder", 0, "Alder Birch Cedar Damson", 0, true},                     // inside
        {"Alder Birch", 0, "Birch Alder", 0, true},
        {"Alder Alder Birch", 0, "Alder Birch", 0, true}, // sets
        {"Alder Birch", 0, "Cedar Damson", 0, false},
        {"Alder Birch", 2001, "Cedar Damson", 2001, true}, // the years
        {"Alder Birch", 2001, "Cedar Damson", 2002, true}, // a year apart
        {"Alder Birch", 2002, "Cedar Damson", 2001, true},
        {"Alder Birch", 2001, "Cedar Damson", 2003, false},
        {"Alder Birch", 2001, "Cedar Damson", 0, false},
        {"Alder Birch", 0, "Cedar Damson", 0, false},
        {"", 0, "", 0, false},
        {"", 0, "Alder", 0, false},
        {"Alder 2001", 0, "Cedar 2001", 0, false}, // years in words do not count
        {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9", 0,
         "AR: \xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9 HD", 0, true},
        {"\xD0\x9C\xD0\x90\xD0\xAF\xD0\x9A", 0, "\xD0\xBC\xD0\xB0\xD1\x8F\xD0\xBA", 0, true},
    };
    for (const Case &entry : cases)
    {
        const TitleFacts a = film(1, "a", entry.a, 5, entry.a_year);
        const TitleFacts b = film(2, "b", entry.b, 5, entry.b_year);
        EXPECT_EQ(ptv::similar(a, b), entry.similar) << entry.a << " / " << entry.b;
        EXPECT_EQ(ptv::similar(b, a), entry.similar) << entry.b << " / " << entry.a;
        EXPECT_EQ(ptv::same_version(a, b), entry.similar) << entry.a << " / " << entry.b;
    }
}

TEST(Versions, YearsWithinOneOnlyWhenBothKnown)
{
    // Unrelated titles, the same id: only the years can make them similar.
    struct Case
    {
        int a;
        int b;
        bool similar;
    };
    const Case cases[] = {
        {2019, 2019, true},  {2019, 2020, true},  {2020, 2019, true}, {1999, 2000, true},
        {2019, 2021, false}, {2019, 2017, false}, {2019, 0, false},   {0, 2019, false},
        {0, 0, false},       {0, 1, false},       {-1, 0, false},     {1, 1, true},
    };
    for (const Case &entry : cases)
    {
        const TitleFacts a = film(1, "a", "Lantern Bay", 5, entry.a);
        const TitleFacts b = film(2, "b", "Copper Fields", 5, entry.b);
        EXPECT_EQ(ptv::similar(a, b), entry.similar) << entry.a << " / " << entry.b;
        EXPECT_EQ(ptv::same_version(a, b), entry.similar) << entry.a << " / " << entry.b;
    }
    // Only within one TMDB id: another id, or none, and the years do nothing.
    EXPECT_FALSE(versions("Lantern Bay", 5, 2019, "Copper Fields", 6, 2020));
    EXPECT_FALSE(versions("Lantern Bay", 0, 2019, "Copper Fields", 0, 2019));
    EXPECT_FALSE(versions("Lantern Bay", 5, 2019, "Copper Fields", 0, 2020));
}

TEST(Versions, FactsAreFoldedSortedAndKnowNoYearBelowOne)
{
    const TitleFacts facts = film(3, "77", "EN - Lantern Bay: Copper (2019) FHD", 77, -4);
    EXPECT_EQ(facts.skey, "vod:0000000000000003:1:77");
    EXPECT_EQ(facts.fold, "en - lantern bay: copper (2019) fhd");
    EXPECT_EQ(facts.norm, "en-lanternbay:copper(2019)fhd");
    EXPECT_EQ(facts.words, (std::vector<std::string>{"bay", "copper", "lantern"}));
    EXPECT_EQ(facts.tmdb, 77);
    EXPECT_EQ(facts.year, 0);
    EXPECT_TRUE(facts.known_grp.empty());
}

TEST(Groups, TransitiveByConstruction)
{
    const TitleFacts a = film(1, "a", "Lantern Bay", 8);
    const TitleFacts b = film(2, "b", "Lantern Bay Grove", 8);
    const TitleFacts c = film(3, "c", "Bay Grove North", 8);
    ASSERT_TRUE(ptv::same_version(a, b));
    ASSERT_TRUE(ptv::same_version(b, c));
    ASSERT_FALSE(ptv::same_version(a, c));
    const Result result = run({c, a, b});
    EXPECT_TRUE(together(result, a, c));
    EXPECT_EQ(result.at(a.skey).size, 3u);
    for (const TitleFacts &member : {a, b, c})
    {
        EXPECT_EQ(result.at(member.skey).grp, a.skey);  // the smallest skey
        EXPECT_EQ(result.at(member.skey).head, c.skey); // "bay grove north" folds first
    }
}

TEST(Groups, KeysAreTheSmallestSkeyAndTheSmallestFoldThenSkey)
{
    const TitleFacts a = film(4, "1", "Lantern Bay (2019)", 8);
    const TitleFacts b = film(2, "9", "Lantern Bay", 8);
    const TitleFacts c = film(3, "5", "Lantern Bay", 8);
    const TitleFacts lone = film(1, "7", "Copper Fields", 8);
    const Result result = run({a, b, c, lone});
    for (const TitleFacts &member : {a, b, c})
        EXPECT_EQ(result.at(member.skey), (Row{b.skey, b.skey, 3}));
    EXPECT_EQ(result.at(lone.skey), (Row{lone.skey, lone.skey, 1}));
}

TEST(Groups, UntitledJoinTheSmallestGrpTitledMemberOfTheirNorm)
{
    const TitleFacts titled = film(3, "1", "Lantern Bay", 8, 2019);
    const TitleFacts again = film(4, "1", "lantern bay", 8, 2019);
    const TitleFacts untitled = film(1, "1", "LANTERN BAY", 0);
    const TitleFacts untitled2 = film(2, "1", "LANTERN bay", 0);
    const TitleFacts other_norm = film(2, "2", "Lantern Bay 2", 0);
    const Result result = run({titled, again, untitled, untitled2, other_norm});
    EXPECT_EQ(result.at(untitled.skey), (Row{untitled.skey, untitled.skey, 4}));
    EXPECT_TRUE(together(result, untitled2, titled));
    EXPECT_TRUE(together(result, again, titled));
    EXPECT_EQ(result.at(other_norm.skey).size, 1u);
}

TEST(Groups, UntitledStayApartWhenTheirNormSpansTwoIds)
{
    const TitleFacts one = film(3, "1", "Lantern Bay", 8);
    const TitleFacts two = film(4, "1", "Lantern Bay", 9);
    const TitleFacts untitled = film(1, "1", "Lantern Bay", 0);
    const TitleFacts untitled2 = film(2, "1", "lantern bay", 0);
    const Result result = run({one, two, untitled, untitled2});
    EXPECT_FALSE(together(result, one, two));
    EXPECT_FALSE(together(result, untitled, one));
    EXPECT_FALSE(together(result, untitled, two));
    EXPECT_TRUE(together(result, untitled, untitled2)); // still Kalvin's rule between them
    EXPECT_EQ(result.at(untitled.skey).size, 2u);
}

TEST(Groups, KnownGroupsAreKeptAndJoined)
{
    // Pass 2: one norm bucket; titled members carry their pass-1 groups.
    TitleFacts titled = film(5, "1", "Lantern Bay", 8);
    titled.known_grp = skey(7, "1");
    TitleFacts titled2 = film(6, "1", "Lantern Bay", 8);
    titled2.known_grp = skey(2, "1");
    TitleFacts titled3 = film(8, "1", "Lantern Bay", 8);
    titled3.known_grp = skey(2, "1");
    const TitleFacts untitled = film(1, "1", "Lantern Bay", 0);
    std::size_t comparisons = 0;
    const Result result = run({titled, titled2, titled3, untitled}, &comparisons);
    EXPECT_EQ(comparisons, 0u); // known members are not compared with each other
    // Two known groups are never merged here, even though they are similar.
    EXPECT_EQ(result.at(titled.skey).grp, skey(7, "1"));
    EXPECT_EQ(result.at(titled2.skey).grp, skey(2, "1"));
    EXPECT_EQ(result.at(titled3.skey).grp, skey(2, "1"));
    // The untitled member joins the smallest known group, which keeps its key.
    EXPECT_EQ(result.at(untitled.skey).grp, skey(2, "1"));
    EXPECT_EQ(result.at(untitled.skey).size, 3u);
    EXPECT_EQ(result.at(titled.skey).size, 1u);
}

TEST(Groups, TwoKnownGroupsAreNeverJoinedThroughAnother)
{
    TitleFacts first = film(1, "1", "Lantern Bay", 8);
    first.known_grp = skey(1, "g");
    const TitleFacts between = film(2, "1", "Lantern Bay", 8);
    TitleFacts second = film(3, "1", "Lantern Bay", 8);
    second.known_grp = skey(9, "g");
    const TitleFacts untitled = film(4, "1", "Lantern Bay", 0);
    const Result result = run({second, untitled, between, first});
    EXPECT_FALSE(together(result, first, second));
    EXPECT_EQ(result.at(first.skey).grp, skey(1, "g"));
    EXPECT_EQ(result.at(second.skey).grp, skey(9, "g"));
    // The member between them, and the untitled one, join the first only.
    EXPECT_TRUE(together(result, between, first));
    EXPECT_TRUE(together(result, untitled, first));
    EXPECT_EQ(result.at(first.skey).size, 3u);
    EXPECT_EQ(result.at(second.skey).size, 1u);
}

TEST(Groups, AKnownGroupMeetsANewMember)
{
    TitleFacts known = film(5, "1", "Lantern Bay", 8);
    known.known_grp = skey(3, "1");
    const TitleFacts fresh = film(1, "1", "Lantern Bay (2019)", 8);
    const Result result = run({known, fresh});
    EXPECT_TRUE(together(result, known, fresh));
    EXPECT_EQ(result.at(fresh.skey).grp, skey(3, "1"));
}

std::vector<TitleFacts> source_titles(int source)
{
    // Each source lists the same few titles in its own way and order.
    const std::vector<std::pair<const char *, std::int64_t>> titles[] = {
        {{"EN - Lantern Bay 4K", 603},
         {"Copper Fields", 0},
         {"Alder Ridge", 41},
         {"Lantern Bay 2", 0}},
        {{"Copper Fields", 0},
         {"FR: Lantern Bay", 603},
         {"Alder Ridge (2011)", 41},
         {"Lantern Bay", 0}},
        {{"lantern bay", 603},
         {"COPPER FIELDS", 0},
         {"Ridge Alder North", 41},
         {"Damson Hill", 603}},
        {{"[DE] Lantern Bay FHD", 603},
         {"Alder Ridge North", 41},
         {"Copper  Fields", 0},
         {"Fir", 0}},
    };
    std::vector<TitleFacts> out;
    int position = 0;
    for (const auto &[name, tmdb] : titles[source - 1])
        out.push_back(film(source, std::to_string(100 + position++), name, tmdb));
    return out;
}

TEST(Groups, IndependentOfSourceOrder)
{
    std::vector<int> order = {1, 2, 3, 4};
    std::optional<Result> first;
    std::mt19937 random(7u);
    int permutations = 0;
    do
    {
        std::vector<TitleFacts> members;
        for (const int source : order)
            for (TitleFacts &facts : source_titles(source))
                members.push_back(std::move(facts));
        std::shuffle(members.begin(), members.end(), random); // provider order too
        const Result result = run(std::move(members));
        if (!first)
            first = result;
        EXPECT_EQ(result, *first);
        ++permutations;
    } while (std::next_permutation(order.begin(), order.end()));
    EXPECT_EQ(permutations, 24);
    // And the groups are the expected ones.
    const Result &result = *first;
    const auto grp = [&](int source, int position)
    { return result.at(skey(source, std::to_string(100 + position))).grp; };
    EXPECT_EQ(grp(1, 0), grp(2, 1)); // the titled Lantern Bays
    EXPECT_EQ(grp(1, 0), grp(4, 0));
    EXPECT_EQ(grp(3, 0), grp(1, 0));
    EXPECT_EQ(grp(2, 3), grp(1, 0)); // untitled, joins through "lantern bay": one id in its norm
    EXPECT_NE(grp(3, 3), grp(1, 0)); // same id, unrelated title
    EXPECT_NE(grp(1, 3), grp(1, 0)); // "Lantern Bay 2"
    EXPECT_EQ(grp(1, 1), grp(2, 0)); // Copper Fields, no ids
    EXPECT_EQ(grp(1, 1), grp(3, 1));
    EXPECT_EQ(grp(1, 1), grp(4, 2));
    EXPECT_EQ(grp(1, 2), grp(2, 2)); // Alder Ridge
    EXPECT_EQ(grp(1, 2), grp(4, 1));
    EXPECT_EQ(grp(1, 2), grp(3, 2)); // through "Alder Ridge North"
}

TEST(Groups, StableWhenASourceMoves)
{
    std::vector<TitleFacts> before;
    for (const int source : {1, 2, 3, 4})
        for (TitleFacts &facts : source_titles(source))
            before.push_back(std::move(facts));
    // Source 4 moves to the top, and source 2 lists its titles in another order.
    std::vector<TitleFacts> after = source_titles(4);
    for (const int source : {1, 2, 3})
    {
        std::vector<TitleFacts> titles = source_titles(source);
        if (source == 2)
            std::reverse(titles.begin(), titles.end());
        for (TitleFacts &facts : titles)
            after.push_back(std::move(facts));
    }
    EXPECT_EQ(run(before), run(after));
    // A source taken away leaves the others' groups whole.
    std::vector<TitleFacts> without;
    for (const int source : {1, 2, 4})
        for (TitleFacts &facts : source_titles(source))
            without.push_back(std::move(facts));
    const Result result = run(without);
    EXPECT_EQ(result.at(skey(1, "100")).grp, result.at(skey(4, "100")).grp);
    EXPECT_EQ(result.at(skey(1, "100")).grp, skey(1, "100"));
}

TEST(Groups, LargeClusterIsBoundedAndDeterministic)
{
    constexpr int kCount = 3000;
    std::vector<TitleFacts> members;
    for (int at = 0; at < kCount; ++at)
    {
        char id[16];
        std::snprintf(id, sizeof(id), "%05d", at);
        members.push_back(
            film(1 + at % 4, id, at % 2 ? "Lantern Bay (2019)" : "EN - Lantern Bay", 8));
    }
    // Like only the last member (past the first 64 keys), so never compared with it.
    TitleFacts odd = film(9, "x", "Copper Fields Of Lantern Damson Elm Fir", 8);
    odd.year = 1977;
    members[kCount - 1].year = 1977;
    members.push_back(odd);

    std::size_t comparisons = 0;
    const Result result = run(members, &comparisons);
    EXPECT_LE(comparisons, ptv::kGroupCompareLimit * members.size());
    EXPECT_EQ(result.at(odd.skey).size, 1u);
    EXPECT_EQ(result.at(members[0].skey).size, static_cast<std::uint32_t>(kCount));

    std::mt19937 random(11u);
    std::shuffle(members.begin(), members.end(), random);
    std::size_t again = 0;
    EXPECT_EQ(run(members, &again), result);
    EXPECT_EQ(again, comparisons);
}

TEST(Groups, SmallClustersCompareEveryPair)
{
    std::vector<TitleFacts> members;
    for (int at = 0; at < 10; ++at)
        members.push_back(film(1, std::to_string(at), "Lantern Bay", 8));
    std::size_t comparisons = 0;
    run(members, &comparisons);
    EXPECT_EQ(comparisons, 45u);
    EXPECT_TRUE(run({}).empty());
}

} // namespace
