// ProsperoTV - The copy index and copy groups across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
// Every channel name here is invented.
#include "tv/copy_index.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{

struct Row
{
    std::string name, tvg_id;
    std::uint32_t source = 0, row = 0;
};

std::vector<ptv::CopyChannel> channels(const std::vector<Row> &rows)
{
    std::vector<ptv::CopyChannel> out;
    for (const Row &row : rows)
        out.push_back({ptv::channel_copy_key(row.name, row.tvg_id), row.source, row.row, row.name,
                       row.tvg_id});
    return out;
}

// Each set as (country, its members' "source/row"), in play order.
using Sets = std::vector<std::pair<std::string, std::vector<std::string>>>;

Sets sets(const std::vector<Row> &rows, const std::vector<ptv::PrefixEvidence> &evidence = {},
          ptv::CopyRules rules = {})
{
    const std::vector<ptv::CopyChannel> in = channels(rows);
    Sets out;
    for (const ptv::CopySet &set : ptv::copy_sets(in, evidence, rules))
    {
        std::vector<std::string> members;
        for (const std::uint32_t member : set.members)
            members.push_back(std::to_string(rows[member].source) + "/" +
                              std::to_string(rows[member].row));
        out.emplace_back(set.country, std::move(members));
    }
    return out;
}

// A source whose tvg-ids read `lead` as `country` `agree` times in `total`.
ptv::PrefixEvidence evidence(const std::string &lead, const std::string &country, int agree,
                             int total, const std::string &other = "mk")
{
    ptv::PrefixEvidence out;
    for (int i = 0; i < total; ++i)
        out.count(lead + ": Filler " + std::to_string(i),
                  "filler" + std::to_string(i) + "." + (i < agree ? country : other));
    return out;
}

} // namespace

TEST(CopyIndex, TwelveBytesPerChannelWithoutLoneOrTimeshiftedRows)
{
    static_assert(sizeof(ptv::CopyIndex::Entry) == 12);
    ptv::CopyIndex index;
    const std::uint32_t total = 3000;
    index.reserve(total);
    std::uint32_t added = 0;
    for (std::uint32_t row = 0; row < total; ++row)
    {
        const std::string name = row % 10 == 0   ? "##### Group " + std::to_string(row) + " #####"
                                 : row % 10 == 1 ? "Kestrel " + std::to_string(row) + " +1"
                                                 : "Kestrel " + std::to_string(row % 500);
        added += index.add(row, ptv::channel_copy_key(name), name);
    }
    index.finish();
    EXPECT_EQ(added, total * 8 / 10);
    EXPECT_EQ(index.size(), added);
    EXPECT_LE(index.bytes(), 12u * index.size());

    const auto found = index.find(ptv::channel_copy_key("Kestrel 7").key);
    ASSERT_EQ(found.size(), 6u);
    for (std::size_t at = 0; at < found.size(); ++at)
    {
        EXPECT_EQ(found[at].row % 500, 7u);
        EXPECT_EQ(found[at].key(), ptv::channel_copy_key("Kestrel 7").key);
        if (at > 0)
            EXPECT_LT(found[at - 1].row, found[at].row);
    }
    EXPECT_TRUE(index.find(ptv::channel_copy_key("Kestrel 11 +1").key).empty());
    EXPECT_TRUE(index.find(0).empty());

    // copy.lone decides, not key 0; a bare '+' is no timeshift.
    ptv::CopyIndex keys;
    ptv::CopyKey zero;
    EXPECT_TRUE(keys.add(1, zero, "Harbour"));
    ptv::CopyKey lone;
    lone.key = 42;
    lone.lone = true;
    EXPECT_FALSE(keys.add(2, lone, "Harbour"));
    EXPECT_TRUE(keys.add(3, ptv::channel_copy_key("Harbour+"), "Harbour+"));
    keys.finish();
    ASSERT_EQ(keys.find(0).size(), 1u);
    EXPECT_EQ(keys.find(0)[0].row, 1u);
    EXPECT_TRUE(keys.find(42).empty());
    const std::uint64_t high = 0xF123456789ABCDEFull;
    ptv::CopyKey big;
    big.key = high;
    ptv::CopyIndex wide;
    wide.add(9, big, "Harbour");
    wide.finish();
    ASSERT_EQ(wide.find(high).size(), 1u);
    EXPECT_EQ(wide.find(high)[0].key(), high);
}

TEST(Copies, OrderLastChosenThenSourceThenProvider)
{
    const std::vector<Row> rows = {
        {"UK: Kestrel News", "", 2, 4},
        {"Kestrel News HD", "", 0, 9},
        {"UK| Kestrel News", "", 1, 3},
        {"Kestrel News", "", 0, 2},
    };
    EXPECT_EQ(sets(rows), (Sets{{"uk", {"0/2", "0/9", "1/3", "2/4"}}}));

    const std::vector<ptv::CopyChannel> in = channels(rows);
    std::vector<ptv::CopySet> found = ptv::copy_sets(in);
    ASSERT_EQ(found.size(), 1u);
    ptv::order_copies(found[0], in, 0u); // "2/4" was chosen last
    EXPECT_EQ(found[0].members, (std::vector<std::uint32_t>{0, 3, 1, 2}));
    ptv::order_copies(found[0], in, 7u); // not a member
    EXPECT_EQ(found[0].members, (std::vector<std::uint32_t>{3, 1, 2, 0}));
    ptv::order_copies(found[0], in, 2u);
    EXPECT_EQ(found[0].members, (std::vector<std::uint32_t>{2, 3, 1, 0}));
}

TEST(Copies, TimeshiftIsNeverOffered)
{
    const std::vector<Row> rows = {
        {"Kestrel Sports", "", 0, 0},    {"Kestrel Sports +1", "", 1, 0},
        {"Kestrel Sports+1", "", 2, 0},  {"Kestrel Sports", "", 3, 0},
        {"Kestrel Sports +24", "", 1, 1}, {"Kestrel Sports+", "", 0, 1},
        {"Kestrel Sports +", "", 2, 1},
    };
    // Digits only before the '+', or an age tag: no timeshift, offered as copies.
    for (const char *name : {"1+1", "UA: 1+1", "1+1 HD", "Gull +18"})
        EXPECT_FALSE(ptv::channel_copy_name(name).timeshift) << name;
    EXPECT_TRUE(ptv::channel_copy_name("Gull +1").timeshift);
    // "1" is weak: equal tvg-ids join it across sources.
    EXPECT_EQ(sets({{"1+1", "one.plus", 0, 0}, {"1+1 HD", "one.plus", 1, 0}}),
              (Sets{{"", {"0/0", "1/0"}}}));
    EXPECT_EQ(sets({{"Gull +18", "", 0, 0}, {"Gull +18", "", 1, 0}}),
              (Sets{{"", {"0/0", "1/0"}}}));
    // The timeshifted feeds are in no set, not even with each other.
    Sets found = sets(rows);
    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (Sets{{"", {"0/0", "3/0"}}, {"", {"0/1", "2/1"}}}));
}

TEST(Copies, LoneRowsAreInNoSet)
{
    const std::vector<Row> rows = {
        {"##### Kestrel #####", "", 0, 0},
        {"##### Kestrel #####", "", 1, 0},
        {"Kestrel", "", 0, 1},
        {"Kestrel", "", 1, 1},
    };
    EXPECT_EQ(sets(rows), (Sets{{"", {"0/1", "1/1"}}}));
}

TEST(Copies, SetsDoNotDependOnTheOrderOfChannelsOrSources)
{
    std::vector<Row> rows = {
        {"UK: Harbour News", "", 0, 0},
        {"Harbour News", "", 1, 0},
        {"Harbour News", "harbournews.us", 2, 0},
        {"UK: Kestrel", "", 0, 1},
        {"Kestrel HD", "", 1, 1},
        {"Kestrel", "", 2, 1},
        {"DE: Kestrel", "", 3, 1},
        {"Kestrel", "kestrel.de", 1, 2},
        {"K1", "", 0, 2},
        {"K1", "", 1, 3},
        {"UK: K1", "", 2, 2},
        {"UK: K1", "", 3, 2},
        {"Gull Radio", "", 3, 3},
        {"BG: Gull Radio", "", 2, 3},
        {"Gull Radio", "gull.ro", 1, 4},
    };
    const std::vector<ptv::PrefixEvidence> proof = {evidence("UK", "uk", 20, 20), {},
                                                    evidence("BG", "bg", 10, 20), {}};
    // By source: an equal set means the same channels, whatever the order.
    const auto by_name = [&](const std::vector<Row> &list, const std::vector<std::uint32_t> &order,
                             const std::vector<ptv::PrefixEvidence> &ev)
    {
        std::set<std::pair<std::string, std::set<std::string>>> out;
        std::vector<ptv::CopyChannel> in = channels(list);
        for (std::size_t at = 0; at < in.size(); ++at)
            in[at].source = order[list[at].source];
        std::vector<ptv::PrefixEvidence> moved(ev.size());
        for (std::size_t at = 0; at < ev.size(); ++at)
            moved[order[at]] = ev[at];
        for (const ptv::CopySet &set : ptv::copy_sets(in, moved))
        {
            std::set<std::string> members;
            for (const std::uint32_t member : set.members)
                members.insert(std::to_string(list[member].source) + "/" +
                               std::to_string(list[member].row));
            out.emplace(set.country, members);
        }
        return out;
    };
    const std::vector<std::uint32_t> same = {0, 1, 2, 3};
    const auto expected = by_name(rows, same, proof);
    EXPECT_EQ(expected.size(), 4u);
    const Sets ordered = sets(rows, proof);
    std::mt19937 random(11u);
    std::vector<std::uint32_t> order = same;
    for (int round = 0; round < 60; ++round)
    {
        std::shuffle(rows.begin(), rows.end(), random);
        EXPECT_EQ(sets(rows, proof), ordered);
        std::shuffle(order.begin(), order.end(), random);
        EXPECT_EQ(by_name(rows, order, proof), expected);
    }
}

TEST(Copies, PrefixEvidenceDecidesPerSource)
{
    // Thin evidence: 19 channels, the tables decide (AR is a language, kept).
    EXPECT_FALSE(evidence("AR", "ar", 19, 19).reading("AR").has_value());
    // 20 channels, 80% agree: a country.
    EXPECT_EQ(evidence("AR", "ar", 16, 20).reading("AR"), "ar");
    // Fewer than 80%: no country, though the tables read one.
    EXPECT_EQ(evidence("BG", "bg", 15, 20).reading("BG"), "");
    // 19 of 24 is under 80%; 20 of 25 is not.
    EXPECT_EQ(evidence("AR", "ar", 19, 24).reading("AR"), "");
    EXPECT_EQ(evidence("AR", "ar", 20, 25).reading("AR"), "ar");
    // Agreeing with no reading: no country, not the tvg-ids' country.
    EXPECT_EQ(evidence("AT", "de", 0, 30).reading("AT"), "");
    // One reading of two must carry the 80% alone.
    EXPECT_EQ(evidence("SA", "za", 17, 20, "sa").reading("SA"), "za");
    EXPECT_EQ(evidence("SA", "za", 12, 20, "sa").reading("SA"), "");
    // Channels without a tvg-id country, or without the prefix, are not counted.
    ptv::PrefixEvidence quiet = evidence("AR", "ar", 19, 19);
    for (int i = 0; i < 30; ++i)
    {
        quiet.count("AR: Gull " + std::to_string(i), "");
        quiet.count("Gull " + std::to_string(i), "gull.ar");
        quiet.count("AR: Gull " + std::to_string(i), "gull.tv"); // a generic domain
    }
    EXPECT_FALSE(quiet.reading("AR").has_value());
    EXPECT_EQ(quiet.prefixes(), 1u);
    // Lower case is the same prefix.
    ptv::PrefixEvidence lower;
    for (int i = 0; i < 20; ++i)
        lower.count("ar: Gull Filler " + std::to_string(i), "gull" + std::to_string(i) + ".ar");
    EXPECT_EQ(lower.reading("AR"), "ar");
}

TEST(Copies, EvidenceMakesAKeptPrefixACountry)
{
    // "AR: " stays in the key either way; the evidence gives source 0 its country.
    const std::vector<Row> rows = {
        {"AR: Kestrel Cinema", "", 0, 0},
        {"AR| Kestrel Cinema", "", 1, 0},
        {"AR: Kestrel Cinema", "kestrel.ae", 2, 0},
    };
    EXPECT_EQ(sets(rows), (Sets{{"ae", {"0/0", "1/0", "2/0"}}}));
    const std::vector<ptv::PrefixEvidence> proof = {evidence("AR", "ar", 20, 20)};
    // ar and ae: the unknown stays out of both.
    EXPECT_EQ(sets(rows, proof), (Sets{}));
    EXPECT_EQ(sets({rows[0], rows[1]}, proof), (Sets{{"ar", {"0/0", "1/0"}}}));
}

TEST(Copies, EvidenceSendsBgAndGrBackToAmbiguous)
{
    const std::vector<Row> rows = {
        {"BG: Gull Radio", "", 0, 0},
        {"BG: Gull Radio", "", 1, 0},
        {"Gull Radio", "gull.ro", 2, 0},
        {"GR: Gull Radio", "", 0, 1},
    };
    // The tables: bg (sources 0 and 1), gr and ro, each alone.
    EXPECT_EQ(sets(rows), (Sets{{"bg", {"0/0", "1/0"}}}));
    // Source 0's BG and GR tvg-ids disagree: its prefixes give no country.
    ptv::PrefixEvidence mixed = evidence("BG", "bg", 10, 20);
    for (int i = 0; i < 20; ++i)
        mixed.count("GR: Filler " + std::to_string(i), "filler.cy");
    const std::vector<ptv::PrefixEvidence> proof = {mixed};
    EXPECT_EQ(mixed.reading("GR"), "");
    // Source 0's two are unknowns now, in a key with bg and ro: their own set.
    EXPECT_EQ(sets(rows, proof), (Sets{{"", {"0/0", "0/1"}}}));
}

TEST(Copies, AChannelsOwnTvgIdCountryAlwaysWins)
{
    const std::vector<ptv::PrefixEvidence> proof = {evidence("AR", "ar", 20, 20),
                                                    evidence("BG", "bg", 0, 20)};
    const auto country = [&](const Row &row)
    {
        const std::vector<Row> rows = {row};
        const std::vector<ptv::CopyChannel> in = channels(rows); // views into rows
        return ptv::copy_country(in[0], ptv::channel_copy_name(row.name), &proof[row.source]);
    };
    EXPECT_EQ(country({"AR: Kestrel", "", 0, 0}), "ar");
    EXPECT_EQ(country({"AR: Kestrel", "kestrel.ae", 0, 0}), "ae");
    EXPECT_EQ(country({"BG: Kestrel", "", 1, 0}), "");
    EXPECT_EQ(country({"BG: Kestrel", "kestrel.bg", 1, 0}), "bg");
    EXPECT_EQ(country({"UK: Kestrel", "", 1, 0}), "uk"); // no evidence for UK
    EXPECT_EQ(country({"Kestrel", "", 0, 0}), "");
}

TEST(Copies, UnknownsJoinAKnownCountryOnlyWithATellingName)
{
    const ptv::CopyRules on{true};
    const ptv::CopyRules off{false};
    // One word of 5 characters: kept out of the uk set.
    const std::vector<Row> short_name = {{"UK: Gully", "", 0, 0}, {"Gully", "", 1, 0},
                                         {"Gully", "", 2, 0}};
    EXPECT_EQ(sets(short_name, {}, off), (Sets{{"uk", {"0/0", "1/0", "2/0"}}}));
    EXPECT_EQ(sets(short_name, {}, on), (Sets{{"", {"1/0", "2/0"}}}));
    // 6 characters, or 2 words: they join.
    EXPECT_EQ(sets({{"UK: Gullys", "", 0, 0}, {"Gullys", "", 1, 0}}, {}, on),
              (Sets{{"uk", {"0/0", "1/0"}}}));
    EXPECT_EQ(sets({{"UK: Gu Ly", "", 0, 0}, {"Gu Ly", "", 1, 0}}, {}, on),
              (Sets{{"uk", {"0/0", "1/0"}}}));
    // Or a tvg-id a known member has, ASCII case aside.
    EXPECT_EQ(sets({{"UK: Gully", "Gully.Radio", 0, 0}, {"Gully", "gully.radio", 1, 0}}, {}, on),
              (Sets{{"uk", {"0/0", "1/0"}}}));
    EXPECT_EQ(sets({{"UK: Gully", "gully.one", 0, 0}, {"Gully", "gully.two", 1, 0}}, {}, on),
              (Sets{}));
    // Known countries meet as before.
    EXPECT_EQ(sets({{"UK: Gully", "", 0, 0}, {"Gully", "gully.uk", 1, 0}}, {}, on),
              (Sets{{"uk", {"0/0", "1/0"}}}));
    // On by default.
    EXPECT_TRUE(ptv::CopyRules{}.guard_unknowns);
    EXPECT_EQ(sets(short_name), sets(short_name, {}, on));
    // A lead tag kept in the key is no word: "ar gully" is one word of 5.
    EXPECT_EQ(sets({{"UK: Ar Gully", "", 0, 0}, {"AR: Gully", "", 1, 0}}, {}, on), (Sets{}));
    // Three sources: one unknown matches by tvg-id, one does not.
    EXPECT_EQ(sets({{"UK: Gully", "gully.radio", 0, 0},
                    {"Gully", "GULLY.radio", 1, 0},
                    {"Gully", "", 2, 0}},
                   {}, on),
              (Sets{{"uk", {"0/0", "1/0"}}}));
}

TEST(Copies, OneParseGivesTheKeyAndTheNameFacts)
{
    for (const char *name : {"AR: Kestrel", "uk| Kestrel +1", "Kestrel", "[SA] Kestrel HD"})
    {
        ptv::CopyName facts;
        const ptv::CopyKey key = ptv::channel_copy_key(name, "", &facts);
        const ptv::CopyName again = ptv::channel_copy_name(name);
        EXPECT_EQ(key.key, ptv::channel_copy_key(name).key) << name;
        EXPECT_EQ(facts.lead, again.lead) << name;
        EXPECT_EQ(facts.readings, again.readings) << name;
        EXPECT_EQ(facts.timeshift, again.timeshift) << name;
        ptv::CopyIndex a;
        ptv::CopyIndex b;
        EXPECT_EQ(a.add(0, key, facts), b.add(0, key, name)) << name;
    }
    // Facts carried in are used as they are.
    ptv::CopyName shifted;
    shifted.timeshift = true;
    const std::vector<Row> gulls = {{"Gull", "", 0, 0}, {"Gull", "", 1, 0}};
    std::vector<ptv::CopyChannel> in = channels(gulls); // views into gulls
    EXPECT_EQ(ptv::copy_sets(in).size(), 1u);
    in[0].facts = &shifted;
    EXPECT_TRUE(ptv::copy_sets(in).empty());
}

TEST(Copies, AWeakKeyCanGiveTwoUnknownSetsOfOneKey)
{
    // One set per source: copy_choice, keyed on (key, country), sees one.
    const std::vector<Row> rows = {
        {"K2", "", 0, 0}, {"K2", "", 0, 1}, {"K2", "", 1, 0}, {"K2", "", 1, 1}};
    const std::vector<ptv::CopyChannel> in = channels(rows);
    const std::vector<ptv::CopySet> found = ptv::copy_sets(in);
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].key, found[1].key);
    EXPECT_EQ(found[0].country, "");
    EXPECT_EQ(found[1].country, "");
    EXPECT_EQ(sets(rows), (Sets{{"", {"0/0", "0/1"}}, {"", {"1/0", "1/1"}}}));
}

TEST(Copies, WeakKeysStillGoThroughCopyGroups)
{
    // Short names split by source unless the tvg-ids or a known country agree.
    const std::vector<Row> rows = {
        {"K2", "", 0, 0},
        {"K2", "", 0, 1},
        {"K2", "", 1, 0},
        {"UK: K2", "", 2, 0},
        {"UK: K2", "", 3, 0},
    };
    EXPECT_EQ(sets(rows, {}, ptv::CopyRules{false}),
              (Sets{{"uk", {"2/0", "3/0"}}, {"", {"0/0", "0/1"}}}));
}
