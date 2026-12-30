// ProsperoTV - The copy key of live channels.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
// Every channel name here is invented.
#include "tv/channel_copy.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <algorithm>
#include <iterator>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

struct Case
{
    const char *name;
    const char *text;
    ptv::Quality quality;
    const char *country = "";
};

// FNV-1a 64 with StableId's offset basis.
std::uint64_t fnv(std::string_view text)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (const char c : text)
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return hash;
}

void check(const Case &entry)
{
    ptv::Quality quality = ptv::kQualityCount;
    std::string country = "?";
    EXPECT_EQ(ptv::channel_copy_text(entry.name, &quality, &country), entry.text) << entry.name;
    EXPECT_EQ(quality, entry.quality) << entry.name;
    EXPECT_EQ(country, entry.country) << entry.name;
    const ptv::CopyKey key = ptv::channel_copy_key(entry.name);
    EXPECT_EQ(key.quality, entry.quality) << entry.name;
    EXPECT_EQ(key.country, entry.country) << entry.name;
    // Nothing left: a lone row, key 0.
    EXPECT_EQ(key.key, *entry.text == '\0' ? 0 : fnv(entry.text)) << entry.name;
}

bool copies(const char *a, const char *b)
{
    return ptv::same_copy(ptv::channel_copy_key(a), ptv::channel_copy_key(b));
}

TEST(Copies, QualityTagsLeadingAndTrailingAreAttributes)
{
    using namespace ptv;
    const Case cases[] = {
        {"Harbour News", "harbour news", kQualityAny},
        {"HD: Harbour News", "harbour news", kQualityHd},
        {"Harbour News FHD", "harbour news", kQualityFullHd},
        {"HD Harbour News", "harbour news", kQualityHd},
        {"hd:Harbour News", "harbour news", kQualityHd},
        {"SD - Harbour News", "harbour news", kQualitySd},
        {"[4K] Harbour News", "harbour news", kQualityUhd},
        {"(UHD)Harbour News", "harbour news", kQualityUhd},
        {"|FHD| Harbour News", "harbour news", kQualityFullHd},
        {"Harbour News [4K]", "harbour news", kQualityUhd},
        {"Harbour News (HD)", "harbour news", kQualityHd},
        {"Harbour News: SD", "harbour news", kQualitySd},
        {"Harbour News hd", "harbour news", kQualityHd},
        {"Harbour News \xE1\xB4\xB4\xE1\xB4\xB0", "harbour news", kQualityHd}, // ᴴᴰ
        {"Harbour News \xE1\xB5\x81\xE1\xB4\xB4\xE1\xB4\xB0", "harbour news", kQualityUhd}, // ᵁᴴᴰ
        {"Harbour News \xEF\xBC\xA6\xEF\xBC\xA8\xEF\xBC\xA4", "harbour news",
         kQualityFullHd}, // ＦＨＤ
        // Several: the best one.
        {"SD: Harbour News UHD", "harbour news", kQualityUhd},
        {"Harbour News HD FHD", "harbour news", kQualityFullHd},
        {"HD: [4K] Harbour News", "harbour news", kQualityUhd},
        {"[4K] HD: Harbour News", "harbour news", kQualityUhd},
        {"Harbour News FHD SD", "harbour news", kQualityFullHd},
        // Not a tag: inside the name, glued to a word, or the whole name.
        {"Harbour 4K News", "harbour 4k news", kQualityAny},
        {"Harbour NewsHD", "harbour newshd", kQualityAny},
        {"HDHarbour News", "hdharbour news", kQualityAny},
        {"Harbour News HDR", "harbour news hdr", kQualityAny},
        {"Harbour News 8K", "harbour news 8k", kQualityAny},
        {"Harbour News-HD", "harbour news hd", kQualityAny},
        {"HD", "hd", kQualityAny},
        {"[HD]", "hd", kQualityAny},
        {"HD: ", "hd", kQualityAny},
        {"", "", kQualityAny},
    };
    for (const Case &entry : cases)
        check(entry);
    EXPECT_TRUE(copies("HD: Harbour News", "Harbour News FHD"));
}

TEST(Copies, CountryPrefixesBecomeTheCountry)
{
    using namespace ptv;
    const Case cases[] = {
        {"GB: Harbour News", "harbour news", kQualityAny, "uk"}, // GB reads UK
        {"US: Harbour News", "harbour news", kQualityAny, "us"},
        {"DE| Harbour News", "harbour news", kQualityAny, "de"},
        {"HD: GB: Harbour News", "harbour news", kQualityHd, "uk"}, // HD is not a country
        {"GB: HD Harbour News", "harbour news", kQualityHd, "uk"},
        // Whichever separator.
        {"UK| Harbour News", "harbour news", kQualityAny, "uk"},
        {"UK:Harbour News", "harbour news", kQualityAny, "uk"},
        {"UK - Harbour News", "harbour news", kQualityAny, "uk"},
        {"UK | Harbour News", "harbour news", kQualityAny, "uk"},
        {"[UK] Harbour News", "harbour news", kQualityAny, "uk"},
        {"|UK| Harbour News", "harbour news", kQualityAny, "uk"},
        {"UK: FR: Harbour News", "fr harbour news", kQualityAny, "uk"}, // one only
        // Not a country: other prefixes stay, the separator a space.
        {"USA: Harbour News HD", "harbour news", kQualityHd, "us"},
        {"FRA: Harbour News", "fra harbour news", kQualityAny},
        // Not a country code: stays in the key.
        {"EN: Harbour News", "en harbour news", kQualityAny},
        {"XQ: Harbour News", "xq harbour news", kQualityAny},
        {"[EN] Harbour News", "en harbour news", kQualityAny},
        // Country codes that mean something else as a prefix: stay in the key.
        {"AR: Harbour News", "ar harbour news", kQualityAny},
        {"[AR] Harbour News", "ar harbour news", kQualityAny},
        {"TV: Harbour News", "tv harbour news", kQualityAny},
        {"MU | Harbour News", "mu harbour news", kQualityAny},
        {"TM - Harbour News", "tm harbour news", kQualityAny},
        {"NA: Harbour News", "na harbour news", kQualityAny},
        {"AF: Harbour News", "af harbour news", kQualityAny},
        // Ambiguous: out of the key, no country without a tvg-id.
        {"SA: Harbour News", "harbour news", kQualityAny},
        {"IS: Harbour News", "harbour news", kQualityAny},
        {"MO: Harbour News", "harbour news", kQualityAny},
        {"IS: UK: Harbour News", "uk harbour news", kQualityAny}, // one only
        {"KN-Harbour News", "kn harbour news", kQualityAny},
        {"tv: Harbour News", "tv harbour news", kQualityAny},
        {"IN: Harbour News", "harbour news", kQualityAny, "in"}, // still countries
        {"IT: Harbour News", "harbour news", kQualityAny, "it"},
        {"EN | XQ - Harbour News", "en xq harbour news", kQualityAny},
        // Any case, with a separator.
        {"Uk: Harbour News", "harbour news", kQualityAny, "uk"},
        {"fr: Harbour News", "harbour news", kQualityAny, "fr"},
        {"Fr | Harbour News", "harbour news", kQualityAny, "fr"},
        {"de - Harbour News", "harbour news", kQualityAny, "de"},
        // Not all capitals, a hyphen needs a space after it.
        {"al - Harbour News", "harbour news", kQualityAny, "al"},
        {"Al-Harbour News", "al harbour news", kQualityAny},
        {"La-Harbour News", "la harbour news", kQualityAny},
        {"My -Harbour News", "my harbour news", kQualityAny},
        {"AL-Harbour News", "harbour news", kQualityAny, "al"},
        {"[fr] Harbour News", "harbour news", kQualityAny, "fr"},
        {"FR] Harbour News", "harbour news", kQualityAny, "fr"},
        {"up: Harbour News", "up harbour news", kQualityAny}, // not ISO
        {"en: Harbour News", "en harbour news", kQualityAny},
        {"fr Harbour News", "fr harbour news", kQualityAny}, // no separator
        {"France: Harbour News", "france harbour news", kQualityAny},
        // Decorative signs and a space.
        {"FR\xE2\x97\x88 Harbour News", "harbour news", kQualityAny, "fr"},  // diamond
        {"FR \xE2\x98\x85 Harbour News", "harbour news", kQualityAny, "fr"}, // star
        {"fr\xE2\x98\x85\xE2\x98\x85 Harbour News", "harbour news", kQualityAny, "fr"},
        {"FR\xC2\xBB Harbour News", "harbour news", kQualityAny, "fr"},   // guillemet
        {"FR\xE2\x97\x88Harbour News", "fr harbour news", kQualityAny},   // no space
        {"FR\xE1\xB4\xB4 Harbour News", "frh harbour news", kQualityAny}, // a letter
        {"St. Harbour News", "st harbour news", kQualityAny},             // ASCII '.'
        {"TV\xE2\x97\x88 Harbour News", "tv harbour news", kQualityAny},
        {"UK Harbour News", "uk harbour news", kQualityAny},
        {"UK:", "uk", kQualityAny},
        {"Harbour UK: News", "harbour uk news", kQualityAny},
        // Other punctuation as spaces.
        {"Harbour-News!", "harbour news", kQualityAny},
        {"Harbour's News", "harbour s news", kQualityAny},
    };
    for (const Case &entry : cases)
        check(entry);
    EXPECT_TRUE(copies("GB: Harbour News", "GB| Harbour News"));
    EXPECT_TRUE(copies("GB: Harbour News", "UK - Harbour News HD"));
    EXPECT_TRUE(copies("GB: Harbour News", "GB:  HARBOUR news"));
    EXPECT_FALSE(copies("GB: Harbour News", "US: Harbour News"));
    EXPECT_TRUE(copies("GB: Harbour News", "Harbour News")); // unknown matches
    EXPECT_TRUE(copies("USA: Harbour News", "Harbour News"));
    EXPECT_TRUE(copies("USA: Harbour News", "US| Harbour News"));
    EXPECT_TRUE(copies("GB: Harbour News", "gb: Harbour News"));
    EXPECT_TRUE(copies("fr: Harbour News", "FR : Harbour News"));
    EXPECT_TRUE(copies("FR\xE2\x97\x88 Harbour News", "FR : Harbour News"));
    EXPECT_FALSE(copies("TV: Harbour News", "Harbour News"));
}

TEST(Copies, TheTvgIdCountryIsUsedWithoutAPrefix)
{
    using ptv::channel_copy_key;
    using ptv::same_copy;
    // The plan's cases.
    EXPECT_FALSE(same_copy(channel_copy_key("Harbour News", "harbournews.uk"),
                           channel_copy_key("Harbour News", "harbournews.us")));
    EXPECT_TRUE(same_copy(channel_copy_key("Harbour News", "harbournews.uk"),
                          channel_copy_key("Harbour News")));
    EXPECT_TRUE(same_copy(channel_copy_key("UK: Harbour News"),
                          channel_copy_key("Harbour News", "harbournews.uk")));
    EXPECT_FALSE(same_copy(channel_copy_key("UK: Harbour News"),
                           channel_copy_key("Harbour News", "harbournews.us")));
    // EN is no country: "EN: " stays in the key, so it never folds onto ".uk".
    EXPECT_FALSE(same_copy(channel_copy_key("EN: Harbour News"),
                           channel_copy_key("Harbour News", "harbournews.uk")));
    EXPECT_EQ(channel_copy_key("EN: Harbour News", "harbournews.uk").country, "uk");
    EXPECT_FALSE(same_copy(channel_copy_key("XQ: Harbour News"), channel_copy_key("Harbour News")));
    // "TV: " is a platform: it stays in the key. ".tv" is a generic domain.
    EXPECT_FALSE(same_copy(channel_copy_key("TV: Harbour News"),
                           channel_copy_key("Harbour News", "harbournews.tv")));
    EXPECT_EQ(channel_copy_key("TV: Harbour News").country, "");
    EXPECT_EQ(channel_copy_key("Harbour News", "harbournews.tv").country, "");
    // "SA: " is ambiguous (Saudi Arabia or South Africa): out of the key always, a
    // country from the tvg-id only.
    EXPECT_EQ(channel_copy_key("SA: Harbour News", "harbournews.za").country, "za");
    EXPECT_EQ(channel_copy_key("SA: Harbour News", "harbournews.za").key,
              channel_copy_key("Harbour News").key);
    EXPECT_EQ(channel_copy_key("SA: Harbour News", "harbournews.sa").key,
              channel_copy_key("Harbour News").key);
    EXPECT_EQ(channel_copy_key("SA: Harbour News").key, channel_copy_key("Harbour News").key);
    EXPECT_EQ(channel_copy_key("SA: Harbour News").country, "");
    EXPECT_EQ(channel_copy_key("SA: Harbour News", "harbournews.fr").key,
              channel_copy_key("Harbour News").key);
    EXPECT_EQ(channel_copy_key("SA: Harbour News", "harbournews.fr").country, "fr");
    EXPECT_EQ(channel_copy_key("SA: Harbour News", "harbournews").country, "");
    // "AR: " is Arabic, never Argentina; ".ar" is still Argentina.
    EXPECT_NE(channel_copy_key("AR: Harbour News").key,
              channel_copy_key("Harbour News", "harbournews.ar").key);
    EXPECT_FALSE(same_copy(channel_copy_key("AR: Harbour News"),
                           channel_copy_key("Harbour News", "harbournews.ar")));
    EXPECT_EQ(channel_copy_key("Harbour News", "harbournews.ar").country, "ar");
    EXPECT_EQ(channel_copy_key("AR: Harbour News", "harbournews.ar").country, "ar");
    EXPECT_EQ(channel_copy_key("AR: Harbour News").country, "");
    // A known tvg-id country wins over the prefix: a state code ("CA: ") on a ".us"
    // channel. Without one the prefix stands. The tvg-id is never hashed.
    EXPECT_EQ(channel_copy_key("CA: Harbour News", "harbournews.us").country, "us");
    EXPECT_EQ(channel_copy_key("CA: Harbour News", "harbournews.us").key,
              channel_copy_key("Harbour News").key);
    EXPECT_TRUE(same_copy(channel_copy_key("CA: Harbour News", "harbournews.us"),
                          channel_copy_key("US: Harbour News")));
    EXPECT_FALSE(same_copy(channel_copy_key("CA: Harbour News", "harbournews.us"),
                           channel_copy_key("CA: Harbour News")));
    EXPECT_EQ(channel_copy_key("CA: Harbour News", "harbournews").country, "ca");
    EXPECT_EQ(channel_copy_key("CA: Harbour News", "harbournews.xq").country, "ca");
    EXPECT_EQ(channel_copy_key("Harbour News", "harbournews.us").key,
              channel_copy_key("Harbour News").key);
    EXPECT_FALSE(same_copy(channel_copy_key("Harbour News"), channel_copy_key("Harbour Newt")));

    struct Id
    {
        const char *tvg_id;
        const char *country;
    };
    const Id ids[] = {
        {"harbournews.uk", "uk"},
        {"HarbourNews.US", "us"},
        {"harbour.news.de", "de"},
        {"harbournews.gb", "uk"},
        {" harbournews.fr ", "fr"},
        {"harbournews", ""},
        {"harbournews.usa", ""},
        {"harbournews.u", ""},
        {".uk", ""},
        {"harbournews.u1", ""},
        {"harbournews.en", ""},
        {"harbournews.XQ", ""},
        {"harbournews.uk@East", "uk"},
        {"harbournews.us@HD", "us"},
        {"harbournews@East.uk", ""},
        {"harbournews.tv", ""},
        {"harbournews.co", ""},
        {"harbournews.me", ""},
        {"harbournews.FM", ""},
        {"harbournews.io", ""},
        {"harbournews.ai", ""},
        {"harbournews.to", ""},
        {"harbournews.cc", ""},
        {"harbournews.ws", ""},
        {"harbournews.ly", ""},
        {"harbournews.gg", ""},
        {"harbournews.am", ""},
        {"harbournews.la", ""},
        {"harbournews.tk", ""},
        {"harbournews.sh", ""},
        {"harbournews.cd", "cd"},
        {"harbournews.zw", "zw"},
        {"harbournews.ad", "ad"},
        {"harbournews.", ""},
        {"", ""},
    };
    for (const Id &id : ids)
    {
        EXPECT_EQ(ptv::tvg_country(id.tvg_id), id.country) << id.tvg_id;
        EXPECT_EQ(channel_copy_key("Harbour News", id.tvg_id).country, id.country) << id.tvg_id;
    }
}

using Named = std::vector<std::pair<std::string, ptv::CopyKey>>;
using Groups = std::vector<std::pair<std::string, std::set<std::string>>>;

ptv::CopyKey key(const char *name, const char *tvg_id = "")
{
    return ptv::channel_copy_key(name, tvg_id);
}

// Each group as its country and its members' names, in output order.
Groups groups(const Named &named)
{
    std::vector<ptv::CopyItem> bucket;
    for (const auto &entry : named)
        bucket.push_back({entry.second, static_cast<std::uint32_t>(bucket.size()), {}});
    Groups out;
    for (const ptv::CopyGroup &group : ptv::copy_groups(bucket))
    {
        std::set<std::string> names;
        for (const std::uint32_t member : group.members)
            names.insert(named[member].first);
        out.emplace_back(group.country, names);
    }
    return out;
}

TEST(Copies, GroupsAreByCountryWithUnknownsJoiningOnlyOne)
{
    // uk ~ unknown ~ us, never uk ~ us: the unknown stays on its own, last.
    Named bridge = {
        {"c", key("Harbour News", "harbournews.us")},
        {"b", key("Harbour News")},
        {"a", key("UK: Harbour News")},
    };
    const Groups three = {{"uk", {"a"}}, {"us", {"c"}}, {"", {"b"}}};
    EXPECT_EQ(groups(bridge), three);
    EXPECT_EQ(groups({{"a", key("UK: Harbour News")}, {"b", key("Harbour News")}}),
              (Groups{{"uk", {"a", "b"}}}));
    EXPECT_EQ(groups({{"a", key("Harbour News", "harbournews.uk")},
                      {"b", key("GB | Harbour News")},
                      {"c", key("Harbour News")}}),
              (Groups{{"uk", {"a", "b", "c"}}}));
    EXPECT_EQ(groups({{"a", key("Harbour News")}, {"b", key("HARBOUR NEWS HD")}}),
              (Groups{{"", {"a", "b"}}}));
    EXPECT_TRUE(ptv::copy_groups({}).empty());

    // Several keys in one call: by key, each grouped on its own.
    Named mixed = {
        {"a", key("UK: Harbour News")},       {"b", key("Harbour News")},
        {"c", key("Kestrel Sports", "k.us")}, {"d", key("Kestrel Sports", "k.de")},
        {"e", key("Kestrel Sports")},         {"f", key("DE: Kestrel Sports HD")},
        {"g", key("Kestrel Sports+")},
    };
    const Groups expected = groups(mixed);
    ASSERT_EQ(expected.size(), 5u);
    const auto count = [&](const std::set<std::string> &names)
    {
        return std::count_if(expected.begin(), expected.end(),
                             [&](const auto &group) { return group.second == names; });
    };
    EXPECT_EQ(count({"a", "b"}), 1);
    EXPECT_EQ(count({"d", "f"}), 1);
    EXPECT_EQ(count({"c"}), 1);
    EXPECT_EQ(count({"e"}), 1);
    EXPECT_EQ(count({"g"}), 1);

    // Any input order: the same groups, in the same order.
    std::mt19937 random(5u);
    for (int round = 0; round < 50; ++round)
    {
        std::shuffle(bridge.begin(), bridge.end(), random);
        EXPECT_EQ(groups(bridge), three);
        std::shuffle(mixed.begin(), mixed.end(), random);
        EXPECT_EQ(groups(mixed), expected);
    }
    // Members are ascending indices into the bucket.
    for (const ptv::CopyGroup &group : ptv::copy_groups({{key("Harbour News"), 0, {}},
                                                         {key("Harbour News"), 1, {}},
                                                         {key("UK: Harbour News"), 2, {}}}))
        EXPECT_TRUE(std::is_sorted(group.members.begin(), group.members.end()));
}

TEST(Copies, LeadTagTablesDecideTheCountry)
{
    using namespace ptv;
    const Case cases[] = {
        // Pure countries.
        {"AU: Harbour News", "harbour news", kQualityAny, "au"},
        {"USA | Harbour News", "harbour news", kQualityAny, "us"},
        {"[USA] Harbour News", "harbour news", kQualityAny, "us"},
        {"usa: Harbour News", "harbour news", kQualityAny, "us"},
        {"ZA - Harbour News", "harbour news", kQualityAny, "za"},
        // A language and its country: a country here.
        {"SE | Harbour News", "harbour news", kQualityAny, "se"},
        {"rs: Harbour News", "harbour news", kQualityAny, "rs"},
        {"BA - Harbour News", "harbour news", kQualityAny, "ba"},
        // Languages: never a country.
        {"ENG: Harbour News", "eng harbour news", kQualityAny},
        {"VO: Harbour News", "vo harbour news", kQualityAny},
        {"GER | Harbour News", "ger harbour news", kQualityAny},
        // Regions.
        {"EX: Harbour News", "ex harbour news", kQualityAny},
        {"SC: Harbour News", "sc harbour news", kQualityAny}, // not Seychelles
        {"SCA | Harbour News", "sca harbour news", kQualityAny},
        // Platforms, topics and packages.
        {"NF: Harbour News", "nf harbour news", kQualityAny}, // not Norfolk Island
        {"HBO: Harbour News", "hbo harbour news", kQualityAny},
        {"VIP: Harbour News", "vip harbour news", kQualityAny},
        {"GR: Harbour News", "harbour news", kQualityAny, "gr"},
        {"BG | Harbour News", "harbour news", kQualityAny, "bg"},
        // Ambiguous, with no tvg-id: out of the key, no country.
        {"SW: Harbour News", "harbour news", kQualityAny},
        {"IR: Harbour News", "harbour news", kQualityAny},
        {"MA: Harbour News", "harbour news", kQualityAny},
        {"[IS] Harbour News", "harbour news", kQualityAny},
        // Not listed: any ISO code is a country; IN is India.
        {"BR: Harbour News", "harbour news", kQualityAny, "br"},
        {"IN: Harbour News", "harbour news", kQualityAny, "in"},
        {"XYZ: Harbour News", "xyz harbour news", kQualityAny},
    };
    for (const Case &entry : cases)
        check(entry);
    // An ambiguous code leaves the key whatever the tvg-id says; the country is the
    // tvg-id's, or unknown.
    struct Reading
    {
        const char *name;
        const char *tvg_id;
        bool out; // the prefix left the key
        const char *country;
    };
    const Reading readings[] = {
        {"IS: Harbour News", "harbournews.is", true, "is"},
        {"IS: Harbour News", "harbournews.il", true, "il"},
        {"IS: Harbour News", "harbournews.fr", true, "fr"},
        {"IS: Harbour News", "", true, ""},
        {"SW: Harbour News", "harbournews.se", true, "se"},
        {"IR: Harbour News", "harbournews.ie", true, "ie"},
        {"IR: Harbour News", "harbournews.ir", true, "ir"},
        {"IR: Harbour News", "harbournews.tv", true, ""},
        {"GR: Harbour News", "harbournews.gr", true, "gr"},
        {"BG: Harbour News", "harbournews.in", true, "in"},
        {"BG: Harbour News", "", true, "bg"},
        {"MA: Harbour News", "harbournews.ma", true, "ma"},
        {"MO: Harbour News", "harbournews.mo", true, "mo"},
        {"SA: Harbour News", "harbournews.za", true, "za"},
        {"SA: Harbour News", "harbournews.sa", true, "sa"},
        {"SW: Harbour News", "harbournews.sw", true, ""}, // .sw is no ISO code
        {"EN: Harbour News", "harbournews.uk", false, "uk"}, // languages never read it
        {"TV: Harbour News", "harbournews.tv", false, ""},
    };
    const std::uint64_t plain = channel_copy_key("Harbour News").key;
    for (const Reading &entry : readings)
    {
        const ptv::CopyKey copy = channel_copy_key(entry.name, entry.tvg_id);
        EXPECT_EQ(copy.key == plain, entry.out) << entry.name << " " << entry.tvg_id;
        EXPECT_EQ(copy.country, entry.country) << entry.name << " " << entry.tvg_id;
    }
}

TEST(Copies, AnAmbiguousTagSplitsNoCopiesInOneSource)
{
    // One source, one channel, with and without a tvg-id and with one that
    // disagrees: one key, one group.
    for (const char *tag : {"IR", "IS", "SA", "SW", "MA", "MO", "GR", "BG"})
    {
        const std::string name = std::string(tag) + ": Kestrel Sports";
        const ptv::CopyKey bare = ptv::channel_copy_key(name);
        for (const char *tvg_id : {"kestrel.ie", "kestrel.ir", "kestrel.is", "kestrel.za",
                                   "kestrel.se", "kestrel.ma", "kestrel.mo", "kestrel.gr",
                                   "kestrel.bg", "kestrel.xq", "kestrel"})
            EXPECT_EQ(ptv::channel_copy_key(name, tvg_id).key, bare.key) << name << " " << tvg_id;
    }
    std::vector<ptv::CopyItem> bucket = {
        {ptv::channel_copy_key("IR: Kestrel Sports", "kestrel.ie"), 0, "kestrel.ie"},
        {ptv::channel_copy_key("IR: Kestrel Sports"), 0, {}},
        {ptv::channel_copy_key("IR: Kestrel Sports HD"), 0, {}},
    };
    const std::vector<ptv::CopyGroup> one = ptv::copy_groups(bucket);
    ASSERT_EQ(one.size(), 1u);
    EXPECT_EQ(one[0].country, "ie");
    EXPECT_EQ(one[0].members, (std::vector<std::uint32_t>{0, 1, 2}));
}

TEST(Copies, WeakKeysAreShortOrDigitsOnly)
{
    struct Weak
    {
        const char *name;
        bool weak;
    };
    const Weak cases[] = {
        {"K1", true},
        {"UK: K1 HD", true},
        {"\xCE\x91\xCE\x92", true}, // ΑΒ
        {"Ab +1", true},
        {"5", true},
        {"24 7", true},
        {"123 HD", true},
        {"", true},
        {"Abc", false},
        {"\xCE\x91\xCE\x92\xCE\x93", false}, // ΑΒΓ
        {"5 Kestrel", false},
        {"K12", false},
        {"Harbour News", false},
    };
    for (const Weak &entry : cases)
        EXPECT_EQ(ptv::channel_copy_key(entry.name).weak, entry.weak) << entry.name;
}

TEST(Copies, WeakKeysSplitBySourceUnlessTheTvgIdsOrCountriesAgree)
{
    struct Row
    {
        const char *label;
        const char *name;
        std::uint32_t source;
        const char *tvg_id;
    };
    std::vector<Row> rows = {
        {"a", "K1", 0, ""},           {"b", "UK: K1", 0, ""},       {"c", "K1", 1, ""},
        {"d", "K1", 2, "kone"},       {"e", "K1 HD", 3, "KONE"},    {"f", "K1", 4, "ktwo.us"},
        {"g", "Harbour News", 5, ""}, {"h", "Harbour News", 6, ""}, {"i", "GB| K1", 7, "k.uk"},
        {"j", "K1", 8, "kone.uk"},    {"k", "US: K1", 4, ""},       {"l", "K1", 9, "kthree.fr"},
    };
    const auto run = [&]
    {
        std::vector<ptv::CopyItem> bucket;
        for (const Row &row : rows)
            bucket.push_back({ptv::channel_copy_key(row.name, row.tvg_id), row.source, row.tvg_id});
        Groups out;
        for (const ptv::CopyGroup &group : ptv::copy_groups(bucket))
        {
            std::set<std::string> names;
            for (const std::uint32_t member : group.members)
                names.insert(rows[member].label);
            out.emplace_back(group.country, names);
        }
        std::sort(out.begin(), out.end(),
                  [](const auto &x, const auto &y) { return x.second < y.second; });
        return out;
    };
    // a and b share a source and i and j their known country: one group. d and e
    // share a tvg-id; f and k a source. c (no country) and l (another) stand
    // alone. Strong keys still merge across sources.
    const Groups expected = {{"uk", {"a", "b", "i", "j"}}, {"", {"c"}},  {"", {"d", "e"}},
                             {"us", {"f", "k"}},          {"", {"g", "h"}}, {"fr", {"l"}}};
    EXPECT_EQ(run(), expected);
    // Any input order: the same partition, and the same output order.
    std::vector<std::pair<std::string, std::set<std::uint32_t>>> first;
    std::mt19937 random(7u);
    for (int round = 0; round < 50; ++round)
    {
        std::shuffle(rows.begin(), rows.end(), random);
        EXPECT_EQ(run(), expected);
        std::vector<ptv::CopyItem> bucket;
        for (const Row &row : rows)
            bucket.push_back({ptv::channel_copy_key(row.name, row.tvg_id), row.source, row.tvg_id});
        std::vector<std::pair<std::string, std::set<std::uint32_t>>> sources;
        for (const ptv::CopyGroup &group : ptv::copy_groups(bucket))
        {
            std::set<std::uint32_t> in;
            for (const std::uint32_t member : group.members)
                in.insert(rows[member].source);
            sources.emplace_back(group.country, in);
        }
        if (round == 0)
            first = sources;
        EXPECT_EQ(sources, first);
    }
    // The weak key's parts, by their smallest source.
    std::vector<std::pair<std::string, std::set<std::uint32_t>>> weak;
    for (const auto &group : first)
        if (!group.second.count(5))
            weak.push_back(group);
    const std::vector<std::pair<std::string, std::set<std::uint32_t>>> in_order = {
        {"uk", {0, 7, 8}}, {"", {1}}, {"", {2, 3}}, {"us", {4}}, {"fr", {9}}};
    EXPECT_EQ(weak, in_order);
}

TEST(Copies, TimeshiftAndPlusNeverMerge)
{
    using namespace ptv;
    const Case cases[] = {
        {"Kestrel Sports+", "kestrel sports +", kQualityAny},
        {"Kestrel Sports +", "kestrel sports +", kQualityAny},
        {"Kestrel Sports +1", "kestrel sports +1", kQualityAny},
        {"Kestrel Sports+1", "kestrel sports +1", kQualityAny},
        {"Kestrel Sports +24", "kestrel sports +24", kQualityAny},
        {"Kestrel Sports HD +1", "kestrel sports +1", kQualityHd},
        {"HD: Kestrel Sports +2", "kestrel sports +2", kQualityHd},
        {"Kestrel Sports [4K]+", "kestrel sports +", kQualityUhd},
        {"Kestrel +1 Sports", "kestrel +1 sports", kQualityAny},
        {"+1", "+1", kQualityAny},
        {"+", "+", kQualityAny},
        {"Kestrel Sports +1000", "kestrel sports +1000", kQualityAny},
        // The timeshift is read after the tags.
        {"Kestrel+ HD", "kestrel +", kQualityHd},
        {"Kestrel+1 HD", "kestrel +1", kQualityHd},
        {"Kestrel +1 [FHD]", "kestrel +1", kQualityFullHd},
        {"HD: Kestrel+ FHD", "kestrel +", kQualityFullHd},
    };
    for (const Case &entry : cases)
        check(entry);
    const char *const names[] = {"Kestrel Sports", "Kestrel Sports+", "Kestrel Sports +1",
                                 "Kestrel Sports +2", "Kestrel Sports +24"};
    std::set<std::uint64_t> keys;
    for (const char *name : names)
        keys.insert(ptv::channel_copy_key(name).key);
    EXPECT_EQ(keys.size(), std::size(names));
    EXPECT_TRUE(copies("Kestrel+ HD", "Kestrel+"));
    EXPECT_TRUE(copies("Kestrel+1 HD", "Kestrel+1"));
    EXPECT_FALSE(copies("Kestrel+ HD", "Kestrel HD"));
}

TEST(Copies, OnlyKnownProviderTagsAreStripped)
{
    using namespace ptv;
    const Case cases[] = {
        {"Harbour News [VIP]", "harbour news", kQualityAny},
        {"|RAW| Harbour News", "harbour news", kQualityAny},
        {"Harbour News (BACKUP)", "harbour news", kQualityAny},
        {"Harbour [alt] News", "harbour news", kQualityAny},
        {"[VIP] HD: Harbour News", "harbour news", kQualityHd},
        {"Harbour News HD [VIP]", "harbour news", kQualityHd},
        {"GB: [VIP] Harbour News", "harbour news", kQualityAny, "uk"},
        // Anything else stays.
        // Bare at the end, decorative letters too, glued or not.
        {"Harbour News VIP", "harbour news", kQualityAny},
        {"Harbour News raw", "harbour news", kQualityAny},
        {"Harbour News BACKUP HD", "harbour news", kQualityHd},
        {"Harbour News HD ALT", "harbour news", kQualityHd},
        {"Harbour News \xE1\xB4\xBF\xE1\xB4\xAC\xE1\xB5\x82", "harbour news", kQualityAny}, // RAW
        {"Harbour News\xE1\xB4\xBF\xE1\xB4\xAC\xE1\xB5\x82", "harbour news", kQualityAny},
        {"Harbour News \xE2\xB1\xBD\xE1\xB4\xB5\xE1\xB4\xBE", "harbour news", kQualityAny}, // VIP
        {"Harbour News\xE1\xB4\xB4\xE1\xB4\xB0", "harbour news", kQualityHd},               // HD
        // Anything else stays.
        {"Harbour News [EXTRA]", "harbour news extra", kQualityAny},
        {"VIP Harbour News", "vip harbour news", kQualityAny},
        {"Harbour Raw News", "harbour raw news", kQualityAny},
        {"Harbour NewsVIP", "harbour newsvip", kQualityAny},
        {"Harbour News [VIPS]", "harbour news vips", kQualityAny},
        {"Harbour News [VIP", "harbour news vip", kQualityAny},
        {"Harbour News {VIP}", "harbour news vip", kQualityAny},
        {"VIP", "vip", kQualityAny},
    };
    for (const Case &entry : cases)
        check(entry);
}

TEST(Copies, CodecsSizesFrameRatesAndStatusNotesAreStripped)
{
    using namespace ptv;
    const Case cases[] = {
        {"Harbour News (1080p)", "harbour news", kQualityAny},
        {"Harbour News (720p)", "harbour news", kQualityAny},
        {"Harbour News [576i]", "harbour news", kQualityAny},
        {"Harbour News 1080p", "harbour news", kQualityAny},
        {"Harbour News [Not 24/7]", "harbour news", kQualityAny},
        {"Harbour News [not  24/7]", "harbour news", kQualityAny},
        {"Harbour News [Geo-blocked]", "harbour news", kQualityAny},
        {"Harbour News (GEO BLOCKED)", "harbour news", kQualityAny},
        {"Harbour News HEVC", "harbour news", kQualityAny},
        {"Harbour News H.265", "harbour news", kQualityAny},
        {"Harbour News h.264 FHD", "harbour news", kQualityFullHd},
        {"Harbour News x265 (720p)", "harbour news", kQualityAny},
        {"HEVC Harbour News", "harbour news", kQualityAny},
        {"Harbour News (HEVC)", "harbour news", kQualityAny},
        {"Harbour News 50FPS", "harbour news", kQualityAny},
        {"Harbour News 60fps HD", "harbour news", kQualityHd},
        {"Harbour News \xE2\x81\xB5\xE2\x81\xB0\xE1\xB6\xA0\xE1\xB5\x96\xCB\xA2", "harbour news",
         kQualityAny}, // superscript 50FPS
        {"Harbour News\xE2\x81\xB6\xE2\x81\xB0\xE1\xB6\xA0\xE1\xB5\x96\xCB\xA2", "harbour news",
         kQualityAny},
        {"Kestrel Sports HEVC +1", "kestrel sports +1", kQualityAny},
        // Not notes.
        {"Harbour 1080 News", "harbour 1080 news", kQualityAny},
        {"Harbour News [Pluto]", "harbour news pluto", kQualityAny},
        {"Harbour News 24/7", "harbour news 24 7", kQualityAny},
        {"Harbour News 5FPS", "harbour news 5fps", kQualityAny},
        {"HEVCHarbour", "hevcharbour", kQualityAny},
        {"1080p", "1080p", kQualityAny},
    };
    for (const Case &entry : cases)
        check(entry);
}

TEST(Copies, AQualityTagAfterANoBreakSpaceIsRead)
{
    using namespace ptv;
    const Case cases[] = {
        {"Harbour News\xC2\xA0HD", "harbour news", kQualityHd},
        {"Harbour News\xE2\x80\xAF"
         "FHD",
         "harbour news", kQualityFullHd}, // narrow
        {"4K\xC2\xA0Harbour News", "harbour news", kQualityUhd},
        {"Harbour\xC2\xA0News", "harbour news", kQualityAny},
    };
    for (const Case &entry : cases)
        check(entry);
}

TEST(Copies, FoldedAndSpacesCollapsedInAnyScript)
{
    using namespace ptv;
    const Case cases[] = {
        {"  Harbour   NEWS  ", "harbour news", kQualityAny},
        {"Harbour\tNews\xC2\xA0"
         "Plus",
         "harbour news plus", kQualityAny},
        {"\xEF\xBC\xA8\xEF\xBD\x81\xEF\xBD\x92\xEF\xBD\x82\xEF\xBD\x8F\xEF\xBD\x95\xEF\xBD\x92 "
         "News",
         "harbour news", kQualityAny}, // full width
        {"\xC3\x89TOILE News", "\xC3\xA9toile news", kQualityAny},
        {"\xD0\x9C\xD0\x90\xD0\xAF\xD0\x9A HD", "\xD0\xBC\xD0\xB0\xD1\x8F\xD0\xBA", kQualityHd},
        // Right to left: the tags are read the same way in the stored order.
        {"\xD9\x82\xD9\x86\xD8\xA7\xD8\xA9 \xD8\xA7\xD9\x84\xD9\x85\xD8\xB1\xD9\x81\xD8\xA3 HD",
         "\xD9\x82\xD9\x86\xD8\xA7\xD9\x87 \xD8\xA7\xD9\x84\xD9\x85\xD8\xB1\xD9\x81\xD8\xA7",
         kQualityHd},
        {"FHD: \xD9\x82\xD9\x86\xD8\xA7\xD8\xA9 \xD8\xA7\xD9\x84\xD9\x85\xD8\xB1\xD9\x81\xD8\xA3",
         "\xD9\x82\xD9\x86\xD8\xA7\xD9\x87 \xD8\xA7\xD9\x84\xD9\x85\xD8\xB1\xD9\x81\xD8\xA7",
         kQualityFullHd},
        {"AR: \xD9\x82\xD9\x86\xD8\xA7\xD8\xA9 \xE2\x80\x8F", "ar \xD9\x82\xD9\x86\xD8\xA7\xD9\x87",
         kQualityAny},
        {"\xD7\xA2\xD7\xA8\xD7\x95\xD7\xA5 \xD7\xA0\xD7\x9E\xD7\x9C [4K]",
         "\xD7\xA2\xD7\xA8\xD7\x95\xD7\xA5 \xD7\xA0\xD7\x9E\xD7\x9C", kQualityUhd},
    };
    for (const Case &entry : cases)
        check(entry);
}

TEST(Copies, TheKeyIsStableIdsFnv)
{
    // FNV-1a 64 with StableId's offset basis: fixed across builds.
    EXPECT_EQ(ptv::channel_copy_key("HD: Harbour News").key, 0x666a628939bdfc39ull);
    EXPECT_EQ(ptv::channel_copy_key("HD: Harbour News").key, fnv("harbour news"));
    EXPECT_NE(ptv::channel_copy_key("Harbour News").key, ptv::channel_copy_key("Harbour Newt").key);
}

TEST(Copies, DividersAndHeadersAreCopiesOfNothing)
{
    struct Row
    {
        const char *name;
        bool lone;
    };
    const Row rows[] = {
        {"#####", true},
        {"=====", true},
        {"", true},
        {"\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85", true}, // ★★★
        {"##### KESTREL SPORTS #####", true},
        {"#### Kestrel Sports ######", true},
        {"## Kestrel/Sports ##", true},
        {"##Kestrel##", true},
        {"=== Kestrel Sports HD ===", true},
        {"\xE2\x9C\xAA \xE2\x9C\xAA Kestrel \xE2\x9C\xAA \xE2\x9C\xAA", true}, // ✪ ✪
        {"\xE2\x96\xBC\xE2\x80\xA2 Kestrel \xE2\x80\xA2\xE2\x96\xBC", true},   // ▼•
        // A channel: signs at one end only, a single sign, brackets, pipes or '+'.
        {"Kestrel Sports", false},
        {"## Kestrel Sports", false},
        {"Kestrel Sports ##", false},
        {"# Kestrel Sports #", false},
        {"* Kestrel *", false},
        {"\xE2\x98\x85 Kestrel Sports \xE2\x98\x85", false}, // ★ x ★
        {"[[Kestrel]]", false},
        {"|+K| Kestrel Sports ++", false},
        {"((Kestrel Sports))", false},
        {"K1", false},
        {"Kestrel+", false},
    };
    for (const Row &row : rows)
    {
        const ptv::CopyKey copy = ptv::channel_copy_key(row.name);
        EXPECT_EQ(copy.lone, row.lone) << row.name;
        EXPECT_EQ(copy.key == 0, row.lone) << row.name;
    }
    // Never a copy, not even of another header.
    EXPECT_FALSE(copies("##### KESTREL SPORTS #####", "Kestrel Sports"));
    EXPECT_FALSE(copies("##### KESTREL SPORTS #####", "##### KESTREL SPORTS #####"));
    EXPECT_FALSE(copies("#####", "====="));
    // Alone in copy_groups, whatever shares its source or name.
    std::vector<ptv::CopyItem> bucket = {
        {ptv::channel_copy_key("##### KESTREL SPORTS #####"), 0, {}},
        {ptv::channel_copy_key("Kestrel Sports"), 0, {}},
        {ptv::channel_copy_key("UK: Kestrel Sports"), 1, {}},
        {ptv::channel_copy_key("#####"), 0, {}},
        {ptv::channel_copy_key("#####"), 1, {}},
        {ptv::channel_copy_key("##### UK #####", "k.uk"), 0, "k.uk"},
    };
    std::set<std::vector<std::uint32_t>> parts;
    for (const ptv::CopyGroup &group : ptv::copy_groups(bucket))
        parts.insert(group.members);
    EXPECT_EQ(parts, (std::set<std::vector<std::uint32_t>>{{0}, {1, 2}, {3}, {4}, {5}}));
}

} // namespace
