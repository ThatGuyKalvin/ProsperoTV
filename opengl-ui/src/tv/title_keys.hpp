// ProsperoTV - The keys that sort, search and match film and series titles.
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

// Words past this are not kept: no real title has as many.
inline constexpr std::size_t kMaxTitleWords = 32;

// The version of the keys made here and in channel_copy: the store (4b) keeps
// them, so any change to a rule or table that changes a key MUST bump this.
// The golden test pins the tables' fingerprints to it.
inline constexpr std::uint32_t kKeysVersion = 1;

// FNV-1a 64 over table entries, each one ended, for the fingerprints.
struct TableDigest
{
    std::uint64_t hash = 1469598103934665603ull;
    void add(std::string_view text);
    void add(std::uint64_t value);
};

// A digest of every table the title keys use (folds, noise words, limits).
std::uint64_t title_tables_fingerprint();

// plain_text(), then small letters: ASCII, Latin-1, Latin Extended-A, Greek and
// Cyrillic. Unicode spaces read as ' ', Arabic-Indic digits as ASCII ones,
// typographic dashes as '-', separator glyphs (┃ │ ¦ ｜ » •) as '|'; ß ı ł ø
// đ æ œ ħ as ss i l o d ae oe h; Arabic alef forms as ا, ى as ي, ة as ه.
// Zero-width, bidi and format marks, the soft hyphen, variation selectors,
// tatweel and tashkeel are dropped. Other accents are kept. ASCII is only
// lowered, as contains_nocase() compares.
std::string fold_word(std::string_view text);

// The folded words of a title, in order, each once, at most kMaxTitleWords.
// A word is a run of ASCII letters and digits, or of other letters: ASCII
// signs, Unicode punctuation and pictures separate words.
std::vector<std::string> title_words(std::string_view name);
void title_words(std::string_view name, std::vector<std::string> &out); // reuses `out`

// Folded, with every space taken out (Kalvin's rule): "lantern  BAY" and
// "LanternBay" are one title; punctuation, prefixes and tags still count.
std::string norm_title(std::string_view name);

// fold_word() with every sign and punctuation as one space, except the ASCII
// signs in `kept`; trimmed. "UK | Harbour-News" reads "uk harbour news".
std::string fold_spaced(std::string_view text, std::string_view kept = {});

// title_words() for the version guard only. Left out:
// - a leading 2-3-letter word followed by " - ", " : ", '|' or ']' ("EN - ",
//   "FR : ", "[DE]"; not "Abc: "), or a short run of tags in capitals before
//   the first " - " ("EN 4K - ", "EN-FR - ", "WORD-EN - ", "X+ - ");
// - kTitleNoise words; language names and "svensk text"/"svenskt tal" in brackets;
// - a last bracketed code in capitals ("(EN)");
// - years 1900-2099.
// All words when that would leave none.
std::vector<std::string> match_words(std::string_view name);

// A tag the guard ignores anywhere: "4k", "1080p", "multi", "eng" (folded).
bool is_title_noise(std::string_view word);

// One field of a provider's JSON object, as the streaming reader saw it.
enum class JsonType : std::uint8_t
{
    missing,
    null,
    boolean,
    number, // `text` is the number as written
    string, // `text` is the string unescaped
    other,  // an object or an array
};
struct JsonField
{
    JsonType type = JsonType::missing;
    std::string_view text;
};

// The TMDB id of a title from `tmdb`, else `tmdb_id`: a whole number > 0
// written as a number, or a string of ASCII digits only. "0", "", null,
// negatives, fractions, "603a" and "N/A" are no id.
std::optional<std::int64_t> parse_tmdb_id(JsonField tmdb, JsonField tmdb_id);

} // namespace ptv
