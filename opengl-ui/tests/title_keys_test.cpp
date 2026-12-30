// ProsperoTV - Folding, title words, norm_title, match_words and TMDB ids.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
// Every title here is invented.
#include "tv/channel_text.hpp"
#include "tv/title_keys.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace
{

using Words = std::vector<std::string>;

struct FoldCase
{
    const char *text;
    const char *folded;
};

TEST(Fold, LowersAsciiAndKeepsEverythingElse)
{
    const FoldCase cases[] = {
        {"", ""},
        {"Lantern Bay", "lantern bay"},
        {"LANTERN BAY: THE RETURN (2019)", "lantern bay: the return (2019)"},
        {"EN - Lantern\tBay [4K]", "en - lantern\tbay [4k]"},
        {"0123456789 !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~",
         "0123456789 !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"},
    };
    for (const FoldCase &entry : cases)
        EXPECT_EQ(ptv::fold_word(entry.text), entry.folded) << entry.text;
}

TEST(Fold, UnicodeCaseDecorationsSpacesAndMarks)
{
    const FoldCase cases[] = {
        // Latin-1 and Extended-A: case only, accents stay.
        {"\xC3\x89"
         "CLAT D'OR",
         "\xC3\xA9"
         "clat d'or"},                                            // ÉCLAT
        {"\xC3\x80\xC3\x9E\xC3\x97", "\xC3\xA0\xC3\xBE\xC3\x97"}, // ÀÞ×: × stays
        {"\xC4\x80\xC5\x81\xC5\xBB", "\xC4\x81l\xC5\xBC"},        // ĀŁŻ
        {"\xC5\xB8", "\xC3\xBF"},                                 // Ÿ
        {"\xC4\xB0ZMIR KALE", "izmir kale"},                      // İ
        {"\xE1\xBA\x9E", "ss"},                                   // ẞ
        // Greek, with the final sigma folded too.
        {"\xCE\xA6\xCE\x91\xCE\xA1\xCE\x9F\xCE\xA3",
         "\xCF\x86\xCE\xB1\xCF\x81\xCE\xBF\xCF\x83"}, // ΦΑΡΟΣ
        {"\xCF\x86\xCE\xAC\xCF\x81\xCE\xBF\xCF\x82",
         "\xCF\x86\xCE\xAC\xCF\x81\xCE\xBF\xCF\x83"}, // φάρος
        {"\xCE\x86\xCE\x8F", "\xCE\xAC\xCF\x8E"},     // ΆΏ
        // Cyrillic.
        {"\xD0\x9C\xD0\x90\xD0\xAF\xD0\x9A", "\xD0\xBC\xD0\xB0\xD1\x8F\xD0\xBA"}, // МАЯК
        {"\xD0\x81\xD0\x9B\xD0\x9A\xD0\x90", "\xD1\x91\xD0\xBB\xD0\xBA\xD0\xB0"}, // ЁЛКА
        // plain_text's decorations, then lowered.
        {"Lantern Bay \xE1\xB4\xB4\xE1\xB4\xB0", "lantern bay hd"},   // ᴴᴰ
        {"\xEF\xBC\xAC\xEF\xBD\x81\xEF\xBD\x8E\xEF\xBD\x94", "lant"}, // Ｌａｎｔ
        // Unicode spaces read as one space; marks with no width go.
        {"Lantern\xC2\xA0"
         "Bay",
         "lantern bay"}, // NBSP
        {"Lantern\xE3\x80\x80"
         "Bay",
         "lantern bay"}, // ideographic space
        {"\xE2\x80\x8F"
         "EN: Lantern",
         "en: lantern"},                                // RLM
        {"Lan\xE2\x80\x8Btern\xEF\xBB\xBF", "lantern"}, // ZWSP, BOM
        {"Lantern\xEF\xB8\x8F", "lantern"},             // VS16
        {"Lan\xC2\xAD"
         "tern",
         "lantern"}, // soft hyphen
        // Arabic and Hebrew have no case: kept, but tatweel goes and digits read as ASCII.
        {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9", "\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87"},
        {"\xD9\x85\xD9\x80\xD9\x86\xD9\x80\xD8\xA7\xD8\xB1\xD8\xA9",
         "\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87"}, // مـنـارة
        {"\xD9\xA2\xD9\xA0\xD9\xA1\xD9\xA9", "2019"}, // ٢٠١٩
        {"\xDB\xB1\xDB\xB3\xDB\xB9\xDB\xB8", "1398"}, // ۱۳۹۸
        {"\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8",
         "\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8"},
        {"\xE7\x81\xAF\xE5\x8F\xB0", "\xE7\x81\xAF\xE5\x8F\xB0"}, // 灯台
        // Bytes that are not UTF-8 are left as they came.
        {"Lan\xFFtern", "lan\xFFtern"},
        {"Lantern\xC3", "lantern\xC3"},
        {"\xE2\x80Lantern", "\xE2\x80lantern"},
    };
    for (const FoldCase &entry : cases)
        EXPECT_EQ(ptv::fold_word(entry.text), entry.folded) << entry.text;
}

TEST(Fold, ExtraFoldsKeepKalvinsRule)
{
    struct FoldCase
    {
        const char *text;
        const char *folded;
    };
    const FoldCase cases[] = {
        // Letters whose fold is not a small letter.
        {"Stra\xC3\x9F"
         "e",
         "strasse"}, // ß
        {"\xE1\xBA\x9E"
         "AL",
         "ssal"},                    // ẞ
        {"K\xC4\xB1rlan", "kirlan"}, // ı
        {"\xC4\xB0rlan", "irlan"},   // İ
        {"\xC5\x81"
         "ak \xC5\x82"
         "ak",
         "lak lak"},                              // Ł ł
        {"\xC3\x98rn \xC3\xB8rn", "orn orn"},     // Ø ø
        {"\xC4\x90ura \xC4\x91ura", "dura dura"}, // Đ đ
        {"\xC3\x86"
         "bel \xC3\xA6"
         "bel",
         "aebel aebel"},                        // Æ æ
        {"\xC5\x92lm \xC5\x93lm", "oelm oelm"}, // Œ œ
        {"\xC4\xA6"
         "al \xC4\xA7"
         "al",
         "hal hal"},                                // Ħ ħ
        {"\xC3\xA9t\xC3\xA9", "\xC3\xA9t\xC3\xA9"}, // other accents stay
        // Arabic: the alef forms, alef maksura, teh marbuta, tashkeel.
        {"\xD8\xA3\xD8\xA5\xD8\xA2\xD9\xB1\xD8\xA7", "\xD8\xA7\xD8\xA7\xD8\xA7\xD8\xA7\xD8\xA7"},
        {"\xD9\x85\xD9\x89", "\xD9\x85\xD9\x8A"},                                 // ى → ي
        {"\xD9\x85\xD8\xA9", "\xD9\x85\xD9\x87"},                                 // ة → ه
        {"\xD9\x85\xD9\x8E\xD9\x86\xD9\x91\xD9\x8B\xD9\xB0", "\xD9\x85\xD9\x86"}, // marks
        // Zero-width, bidi and format marks, the soft hyphen.
        {"Lan\xE2\x80\x8Btern", "lantern"},
        {"Lan\xE2\x80\x8Ctern", "lantern"},
        {"Lan\xC2\xADtern", "lantern"},
        {"\xE2\x80\xABLantern\xE2\x80\xAC", "lantern"},
        {"Lan\xD8\x9Ctern", "lantern"},
        {"Lan\xCD\x8Ftern", "lantern"},
        // Typographic dashes as '-', separator glyphs as '|'.
        {"a\xE2\x80\x90"
         "b\xE2\x80\x93"
         "c\xE2\x80\x94"
         "d\xE2\x80\x95"
         "e\xE2\x88\x92"
         "f",
         "a-b-c-d-e-f"},
        {"a\xE2\x94\x83"
         "b\xE2\x94\x82"
         "c\xC2\xA6"
         "d\xEF\xBD\x9C"
         "e\xC2\xBB"
         "f\xE2\x80\xA2"
         "g\xE2\x96\x8E"
         "h",
         "a|b|c|d|e|f|g|h"},
        {"a\xE2\x80\x96"
         "b",
         "a\xE2\x80\x96"
         "b"}, // ‖ is no separator glyph
    };
    for (const FoldCase &entry : cases)
        EXPECT_EQ(ptv::fold_word(entry.text), entry.folded) << entry.text;
    // Kalvin's rule stands: case-folded, every space out, nothing else taken away.
    EXPECT_EQ(ptv::norm_title("The Lantern  II"), "thelanternii");
    EXPECT_EQ(ptv::norm_title("Lantern \xE2\x80\x93 Bay"), ptv::norm_title("Lantern - Bay"));
    EXPECT_EQ(ptv::norm_title("Lantern \xE2\x80\x93 Bay"), "lantern-bay");
    EXPECT_EQ(ptv::norm_title("Stra\xC3\x9F"
                              "e Bay"),
              ptv::norm_title("STRASSE BAY"));
    EXPECT_EQ(ptv::norm_title("Lantern \xC2\xBB Bay"), "lantern|bay");
    // A dash glyph separates words, and starts a tag run like '-'.
    EXPECT_EQ(ptv::match_words("EN \xE2\x80\x94 Lantern Bay"),
              (std::vector<std::string>{"lantern", "bay"}));
    EXPECT_EQ(ptv::match_words("EN \xE2\x94\x83 Lantern Bay"),
              (std::vector<std::string>{"lantern", "bay"}));
}

TEST(Fold, MatchesContainsNocaseForAscii)
{
    const char *const pairs[][2] = {
        {"Lantern Bay", "BAY"},   {"Lantern Bay", "tern b"},
        {"Lantern Bay", "bays"},  {"LANTERN", "lantern"},
        {"[4K] Lantern", "[4k]"}, {"", ""},
        {"Lantern", ""},          {"a", "A"},
        {"Copper-Fields", "r-f"},
    };
    const auto folded_contains = [](std::string_view text, std::string_view needle)
    { return ptv::fold_word(text).find(ptv::fold_word(needle)) != std::string::npos; };
    for (const auto &pair : pairs)
        EXPECT_EQ(folded_contains(pair[0], pair[1]), ptv::contains_nocase(pair[0], pair[1]))
            << pair[0] << " / " << pair[1];
    // Every printable ASCII text: the same answer.
    std::mt19937 random(20261230u);
    std::uniform_int_distribution<int> letter(0x20, 0x7E);
    std::uniform_int_distribution<int> small(0, 3);
    for (int round = 0; round < 4000; ++round)
    {
        std::string text;
        std::string needle;
        const int length = 1 + round % 12;
        for (int at = 0; at < length; ++at)
            text.push_back(
                static_cast<char>(small(random) == 0 ? letter(random) : "aAbB"[small(random)]));
        const int start = round % length;
        needle = text.substr(static_cast<std::size_t>(start), 1 + round % 3);
        for (char &c : needle)
            if (small(random) == 0)
                c = static_cast<char>(c ^ 0x20) < 0x20 ? c : static_cast<char>(c ^ 0x20);
        ASSERT_EQ(folded_contains(text, needle), ptv::contains_nocase(text, needle))
            << text << " / " << needle;
        ASSERT_EQ(ptv::fold_word(text).size(), text.size());
    }
}

struct WordsCase
{
    const char *name;
    Words words;
};

TEST(Words, TitleWordsSplitFoldAndDeduplicate)
{
    const WordsCase cases[] = {
        {"", {}},
        {"  - : ", {}},
        {"Lantern Bay", {"lantern", "bay"}},
        {"Lantern Bay: The Return (2019)", {"lantern", "bay", "the", "return", "2019"}},
        {"EN - Lantern Bay 4K", {"en", "lantern", "bay", "4k"}},
        {"Bay, bay BAY", {"bay"}},
        {"l'ombre du phare", {"l", "ombre", "du", "phare"}},
        {"Lantern\xC2\xB7"
         "Bay",
         {"lantern", "bay"}}, // middle dot
        {"Lantern\xE2\x80\x94"
         "Bay\xE2\x80\xA6",
         {"lantern", "bay"}}, // em dash, ellipsis
        {"\xC2\xAB"
         "Lantern\xC2\xBB",
         {"lantern"}},                                                     // « »
        {"Lantern \xF0\x9F\x8C\x8A Bay \xE2\x98\x85", {"lantern", "bay"}}, // emoji, star
        {"Lantern\xC2\xA0"
         "Bay",
         {"lantern", "bay"}},
        {"\xC3\x89"
         "clat d'Or",
         {"\xC3\xA9"
          "clat",
          "d", "or"}},
        {"Cafe\xCC\x81 Lantern", {"cafe\xCC\x81", "lantern"}}, // combining acute stays
        {"\xC2\xB5"
         "Lantern",
         {"\xC2\xB5"
          "lantern"}}, // µ is a letter
        // Right to left: Arabic and Hebrew words, their punctuation and marks.
        {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9 \xD8\xA7\xD9\x84\xD8\xA8\xD8\xAD\xD8\xB1",
         {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87", "\xD8\xA7\xD9\x84\xD8\xA8\xD8\xAD\xD8\xB1"}},
        {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9\xD8\x8C\xD8\xA7\xD9\x84\xD8\xA8\xD8\xAD\xD8\xB1"
         "\xD8\x9F",
         {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87",
          "\xD8\xA7\xD9\x84\xD8\xA8\xD8\xAD\xD8\xB1"}}, // ، ؟
        {"\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8 \xE2\x80\x93 \xD7\x94\xD7\x99\xD7\x9D",
         {"\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8", "\xD7\x94\xD7\x99\xD7\x9D"}},
        {"\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8\xD6\xBE\xD7\x94\xD7\x99\xD7\x9D",
         {"\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8", "\xD7\x94\xD7\x99\xD7\x9D"}}, // maqaf
        {"\xE2\x80\x8F\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9 2019\xE2\x80\x8E",
         {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87", "2019"}}, // RLM, LRM
        {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9 \xD9\xA2\xD9\xA0\xD9\xA1\xD9\xA9",
         {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87", "2019"}},
        {"\xE7\x81\xAF\xE5\x8F\xB0\xE3\x80\x81\xE6\xB5\xB7",
         {"\xE7\x81\xAF\xE5\x8F\xB0", "\xE6\xB5\xB7"}},
        {"\xEF\xBC\xAC\xEF\xBD\x81\xEF\xBD\x8E\xEF\xBD\x94\xEF\xBC\x9A\xEF\xBC\xA2", {"lant", "b"}},
    };
    for (const WordsCase &entry : cases)
        EXPECT_EQ(ptv::title_words(entry.name), entry.words) << entry.name;
}

TEST(Words, AtMostTheLimitAndTheBufferIsReused)
{
    std::string name;
    for (int at = 0; at < 50; ++at)
        name += "w" + std::to_string(at) + " ";
    const Words words = ptv::title_words(name);
    ASSERT_EQ(words.size(), ptv::kMaxTitleWords);
    EXPECT_EQ(words.front(), "w0");
    EXPECT_EQ(words.back(), "w31");
    EXPECT_EQ(ptv::match_words(name).size(), ptv::kMaxTitleWords);

    Words buffer = {"stale", "words"};
    ptv::title_words("Copper Fields", buffer);
    EXPECT_EQ(buffer, (Words{"copper", "fields"}));
}

TEST(Norm, CaseAndSpacesOnly)
{
    struct Case
    {
        const char *a;
        const char *b;
        bool same;
    };
    const Case cases[] = {
        {"lantern  BAY", "LanternBay", true},
        {"Lantern Bay", " lantern\tbay ", true},
        {"Lantern\xC2\xA0"
         "Bay",
         "LANTERNBAY", true},
        {"\xE2\x80\x8FLantern Bay", "Lantern Bay", true},
        {"\xC3\x89"
         "CLAT D'OR",
         "\xC3\xA9"
         "clat d'or",
         true},
        {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9 \xD8\xA7\xD9\x84\xD8\xA8\xD8\xAD\xD8\xB1",
         "\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87\xD8\xA7\xD9\x84\xD8\xA8\xD8\xAD\xD8\xB1", true},
        {"Lantern Bay", "Lantern Bay 2", false},
        {"Lantern Bay", "Lantern-Bay", false},
        {"Lantern Bay", "Lantern Bay (2019)", false},
        {"EN - Lantern Bay", "Lantern Bay", false},
        {"Lantern Bay 4K", "Lantern Bay", false},
        {"\xC3\x89"
         "clat",
         "Eclat", false},
    };
    for (const Case &entry : cases)
        EXPECT_EQ(ptv::norm_title(entry.a) == ptv::norm_title(entry.b), entry.same)
            << entry.a << " / " << entry.b;
    EXPECT_EQ(ptv::norm_title(" Lantern  Bay: The Return "), "lanternbay:thereturn");
}

TEST(MatchWords, PrefixesTagsAndYearsAreLeftOut)
{
    const WordsCase cases[] = {
        // The plan's cases.
        {"EN - Lantern Bay 4K", {"lantern", "bay"}},
        {"FR : Lantern Bay", {"lantern", "bay"}},
        {"Up (2009)", {"up"}},
        // A prefix: 2-3 ASCII letters, then '-', ':', '|' or ']'.
        {"UK : Lantern Bay", {"lantern", "bay"}},
        {"POR | Lantern Bay", {"lantern", "bay"}},
        {"|PL| Lantern Bay FHD", {"lantern", "bay"}},
        {"[DE] Lantern Bay [4K]", {"lantern", "bay"}},
        {"EN \xE2\x80\x93 Lantern Bay", {"lantern", "bay"}}, // en dash
        {"EN- Lantern Bay", {"lantern", "bay"}},
        {"EN -Lantern Bay", {"lantern", "bay"}},
        {"[4K] EN - Lantern Bay", {"lantern", "bay"}}, // after a tag, still leading
        {"\xE2\x80\x8F"
         "AR : Lantern Bay",
         {"lantern", "bay"}},
        {"QZ : Lantern Bay", {"lantern", "bay"}},
        // Not a prefix: a colon needs a space on both sides.
        {"FR: Lantern Bay", {"fr", "lantern", "bay"}},
        {"Abc: Lantern Bay", {"abc", "lantern", "bay"}},
        {"EN: 4K", {"en"}},
        // Nor a run of tags that is not in capitals.
        {"Wordly-QZ - Lantern Bay", {"wordly", "qz", "lantern", "bay"}},
        {"Qz 4K - Lantern Bay", {"qz", "lantern", "bay"}},
        {"qz-rx - Lantern Bay", {"qz", "rx", "lantern", "bay"}},
        {"x+ - Lantern Bay", {"x", "lantern", "bay"}},
        {"QZ-Rx - Lantern Bay", {"qz", "rx", "lantern", "bay"}},
        {"QZ:Lantern Bay", {"qz", "lantern", "bay"}},
        {"uk:Lantern Bay", {"uk", "lantern", "bay"}},
        {"QZ :Lantern Bay", {"qz", "lantern", "bay"}},
        {"Up Lantern Bay", {"up", "lantern", "bay"}},
        {"Ox-Lantern Bay", {"ox", "lantern", "bay"}}, // a dash with no space
        {"Mr. Lantern", {"mr", "lantern"}},
        {"Lantern: EN", {"lantern", "en"}},
        {"EN - FR : Lantern", {"fr", "lantern"}}, // one prefix only
        {"ENGL: Lantern", {"engl", "lantern"}},
        {"E: Lantern", {"e", "lantern"}},
        {"24: Lantern", {"24", "lantern"}},
        {"\xC3\x89T: Lantern", {"\xC3\xA9t", "lantern"}},
        // Tags, bare or bracketed, and plain_text's decorations.
        {"Lantern Bay (2019) MULTI SUB", {"lantern", "bay"}},
        {"Lantern Bay [VOSTFR] (FHD) HDR DV", {"lantern", "bay"}},
        {"Lantern Bay - Dubbed - VF", {"lantern", "bay"}},
        {"Lantern Bay UHD HD SD VO VOST SUBS DUB", {"lantern", "bay"}},
        {"Lantern Bay \xE1\xB4\xB4\xE1\xB4\xB0", {"lantern", "bay"}},
        // Years 1900-2099 only.
        {"Lantern Bay 1900 2099", {"lantern", "bay"}},
        {"Lantern Bay 1899 2100", {"lantern", "bay", "1899", "2100"}},
        {"Lantern Bay 2", {"lantern", "bay", "2"}},
        {"Lantern Bay 20190", {"lantern", "bay", "20190"}},
        // More tags, anywhere.
        {"Lantern Bay 1080p HEVC x265", {"lantern", "bay"}},
        {"Lantern Bay 720p x264 HQ", {"lantern", "bay"}},
        {"Lantern Bay 2160p LQ", {"lantern", "bay"}},
        {"Lantern Bay CAM", {"lantern", "bay"}},
        {"Lantern Bay HDCAM", {"lantern", "bay"}},
        {"Lantern Bay [ENG-SUB]", {"lantern", "bay"}},
        {"Lantern Bay ENG", {"lantern", "bay"}},
        {"Lantern Bay (Dubbing) Lektor Napisy", {"lantern", "bay"}},
        {"Lantern Bay Sinhronizirano Audio", {"lantern", "bay"}},
        // Bracketed phrases and language names: only in brackets.
        {"Lantern Bay [Svensk Text]", {"lantern", "bay"}},
        {"Lantern Bay (svenskt  tal)", {"lantern", "bay"}},
        {"Lantern Bay [Svensk]", {"lantern", "bay", "svensk"}},
        {"Svensk Text Lantern", {"svensk", "text", "lantern"}},
        {"Lantern Bay (French)", {"lantern", "bay"}},
        {"Lantern Bay [Italian] (Spanish)", {"lantern", "bay"}},
        {"Lantern Bay (English Audio)", {"lantern", "bay"}},
        {"Lantern Bay [GERMAN]", {"lantern", "bay"}},
        {"French Lantern", {"french", "lantern"}},
        {"Lantern Bay German", {"lantern", "bay", "german"}},
        // A last bracketed code in capitals, often the prefix again.
        {"EN - Lantern Bay (EN)", {"lantern", "bay"}},
        {"Lantern Bay [FR]", {"lantern", "bay"}},
        {"Lantern Bay (QZ) (2019) [4K]", {"lantern", "bay"}},
        {"Lantern (Bay)", {"lantern", "bay"}},              // not capitals
        {"Lantern (EN) Bay", {"lantern", "en", "bay"}},     // not last
        {"Lantern Bay (ENGL)", {"lantern", "bay", "engl"}}, // not 2-3 letters
        {"Lantern Bay (EN FR)", {"lantern", "bay", "en", "fr"}},
        // A short run of tags before the first " - ".
        {"QZ 4K - Lantern Bay", {"lantern", "bay"}},
        {"QZ-4K - Lantern Bay", {"lantern", "bay"}},
        {"QZ-RX - Lantern Bay", {"lantern", "bay"}},
        {"WORDLY-QZ - Lantern Bay", {"lantern", "bay"}},
        {"X+ - Lantern Bay", {"lantern", "bay"}},
        {"QZ FHD MULTI - Lantern Bay", {"lantern", "bay"}},
        {"QZ Lantern - Bay", {"qz", "lantern", "bay"}},
        {"Lantern Glow - Bay Tales", {"lantern", "glow", "bay", "tales"}},
        {"Wordly-QZ Grove - Bay", {"wordly", "qz", "grove", "bay"}},
        {"QZ RX TV 4K - Lantern", {"qz", "rx", "tv", "lantern"}}, // more than 3
        {"Lant+ - Bay", {"lant", "bay"}},                         // "x+" is 1-3 letters
        {"QZ-4K-Lantern Bay", {"qz", "lantern", "bay"}},          // no spaced dash
        // Nothing left: every word.
        {"HD", {"hd"}},
        {"2019", {"2019"}},
        {"EN : 4K", {"en", "4k"}},
        {"", {}},
        // Right to left titles keep their words.
        {"AR : \xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD8\xA9 (2019) FHD",
         {"\xD9\x85\xD9\x86\xD8\xA7\xD8\xB1\xD9\x87"}},
        {"\xD7\xA2\xD7\x91: \xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8",
         {"\xD7\xA2\xD7\x91",
          "\xD7\x9E\xD7\x92\xD7\x93\xD7\x9C\xD7\x95\xD7\xA8"}}, // not ASCII: kept
    };
    for (const WordsCase &entry : cases)
        EXPECT_EQ(ptv::match_words(entry.name), entry.words) << entry.name;
}

TEST(MatchWords, NoiseListIsExact)
{
    for (const char *word : {"4k",
                             "uhd",
                             "fhd",
                             "hd",
                             "sd",
                             "hdr",
                             "dv",
                             "dub",
                             "dubbed",
                             "sub",
                             "subs",
                             "multi",
                             "vostfr",
                             "vost",
                             "vf",
                             "vo",
                             "lq",
                             "hq",
                             "1080p",
                             "720p",
                             "2160p",
                             "cam",
                             "hdcam",
                             "hevc",
                             "x264",
                             "x265",
                             "eng",
                             "dubbing",
                             "sinhronizirano",
                             "audio",
                             "napisy",
                             "lektor"})
        EXPECT_TRUE(ptv::is_title_noise(word)) << word;
    for (const char *word : {"", "4", "k", "h", "hdd", "uhd4k", "dubs", "multis", "vos", "v", "8k",
                             "HD", "lantern", "french", "svensk", "text", "480p", "english"})
        EXPECT_FALSE(ptv::is_title_noise(word)) << word;
}

TEST(MatchWords, AShortWordBeforeASpacedDashIsAPrefix)
{
    // Accepted: a 2-3-letter word before " - " is read as a prefix, even when it
    // belongs to the title. Only the guard sees it, behind a TMDB id match.
    EXPECT_EQ(ptv::match_words("Up - Lantern Bay"), (Words{"lantern", "bay"}));
    EXPECT_EQ(ptv::match_words("Ode - Lantern Bay"), (Words{"lantern", "bay"}));
    EXPECT_EQ(ptv::match_words("Up-Lantern Bay"), (Words{"up", "lantern", "bay"}));
}

TEST(Fold, SpacedTurnsSignsIntoOneSpace)
{
    struct Case
    {
        const char *text;
        const char *kept;
        const char *spaced;
    };
    const Case cases[] = {
        {"UK | Harbour-News", "", "uk harbour news"},
        {"UK: Harbour  News!", "", "uk harbour news"},
        {"  [Harbour] (News)  ", "", "harbour news"},
        {"Kestrel +1", "+", "kestrel +1"},
        {"Kestrel+", "+", "kestrel+"},
        {"Kestrel +1", "", "kestrel 1"},
        {"+1", "+", "+1"},
        {"", "", ""},
        {" - : ", "", ""},
        {"\xC2\xAB"
         "Harbour\xC2\xBB\xE2\x80\x94News",
         "", "harbour news"},
        {"\xD9\x82\xD9\x86\xD8\xA7\xD8\xA9\xD8\x8C\xD8\xA7\xD9\x84\xD9\x85", "",
         "\xD9\x82\xD9\x86\xD8\xA7\xD9\x87 \xD8\xA7\xD9\x84\xD9\x85"},
        {"\xEF\xBC\xAC\xEF\xBD\x81\xEF\xBD\x8E\xEF\xBD\x94\xEF\xBC\x9A\xEF\xBC\xA2", "", "lant b"},
        {"\xE2\x80\x8FUK|Harbour", "", "uk harbour"},
    };
    for (const Case &entry : cases)
        EXPECT_EQ(ptv::fold_spaced(entry.text, entry.kept), entry.spaced) << entry.text;
}

TEST(TmdbId, ParsesNumbersAndDigitStringsOnly)
{
    using ptv::JsonField;
    using ptv::JsonType;
    using Id = std::optional<std::int64_t>;
    struct Case
    {
        JsonField field;
        Id id;
    };
    const Case cases[] = {
        // The plan's cases.
        {{JsonType::number, "603"}, 603},
        {{JsonType::string, "603"}, 603},
        {{JsonType::string, "0"}, std::nullopt},
        {{JsonType::string, ""}, std::nullopt},
        {{JsonType::null, "null"}, std::nullopt},
        {{JsonType::number, "-1"}, std::nullopt},
        {{JsonType::number, "6.5"}, std::nullopt},
        {{JsonType::string, "603a"}, std::nullopt},
        {{JsonType::string, "N/A"}, std::nullopt},
        // More of each.
        {{JsonType::number, "0"}, std::nullopt},
        {{JsonType::number, "603.0"}, 603},
        {{JsonType::number, "603.000"}, 603},
        {{JsonType::number, "603."}, std::nullopt},
        {{JsonType::number, "0.0"}, std::nullopt},
        {{JsonType::number, "6e2"}, std::nullopt},
        {{JsonType::number, "-0"}, std::nullopt},
        {{JsonType::string, "603.0"}, std::nullopt},
        {{JsonType::string, "-603"}, std::nullopt},
        {{JsonType::string, "+603"}, std::nullopt},
        {{JsonType::string, " 603"}, std::nullopt},
        {{JsonType::string, "603 "}, std::nullopt},
        {{JsonType::string, "0603"}, 603},
        {{JsonType::string, "000"}, std::nullopt},
        {{JsonType::string, "null"}, std::nullopt},
        {{JsonType::string, "\xD9\xA6\xD9\xA0\xD9\xA3"}, std::nullopt}, // Arabic-Indic digits
        {{JsonType::string, "9223372036854775807"}, INT64_C(9223372036854775807)},
        {{JsonType::string, "9223372036854775808"}, std::nullopt},
        {{JsonType::number, "99999999999999999999"}, std::nullopt},
        {{JsonType::boolean, "true"}, std::nullopt},
        {{JsonType::other, "603"}, std::nullopt},
        {{JsonType::missing, "603"}, std::nullopt},
        {{JsonType::missing, ""}, std::nullopt},
    };
    for (const Case &entry : cases)
    {
        EXPECT_EQ(ptv::parse_tmdb_id(entry.field, {}), entry.id) << entry.field.text;
        EXPECT_EQ(ptv::parse_tmdb_id({}, entry.field), entry.id) << entry.field.text;
    }
}

TEST(TmdbId, TmdbFirstThenTmdbId)
{
    using ptv::JsonField;
    using ptv::JsonType;
    const JsonField good{JsonType::string, "603"};
    const JsonField other{JsonType::number, "604"};
    EXPECT_EQ(ptv::parse_tmdb_id(good, other), 603);
    EXPECT_EQ(ptv::parse_tmdb_id(other, good), 604);
    EXPECT_EQ(ptv::parse_tmdb_id({JsonType::string, "0"}, other), 604);
    EXPECT_EQ(ptv::parse_tmdb_id({JsonType::string, ""}, other), 604);
    EXPECT_EQ(ptv::parse_tmdb_id({JsonType::null, "null"}, other), 604);
    EXPECT_EQ(ptv::parse_tmdb_id({}, other), 604);
    EXPECT_EQ(ptv::parse_tmdb_id({JsonType::string, "N/A"}, {JsonType::string, "N/A"}),
              std::nullopt);
    EXPECT_EQ(ptv::parse_tmdb_id({}, {}), std::nullopt);
}

} // namespace
