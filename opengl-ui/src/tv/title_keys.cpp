// ProsperoTV - The keys that sort, search and match film and series titles.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/title_keys.hpp"

#include "tv/channel_text.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace ptv
{

namespace
{

// One code point; a byte that starts none is returned as itself, `whole` false.
std::uint32_t next_code(std::string_view text, std::size_t *index, bool *whole)
{
    const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(text[at]); };
    const std::size_t at = *index;
    const unsigned char lead = byte(at);
    const std::size_t length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    *whole = false;
    if (lead < 0x80 || length == 1 || at + length > text.size())
    {
        ++*index;
        *whole = lead < 0x80;
        return lead;
    }
    std::uint32_t code = lead & (0xFFu >> (length + 1));
    for (std::size_t i = 1; i < length; ++i)
    {
        if ((byte(at + i) & 0xC0) != 0x80)
        {
            ++*index;
            return lead;
        }
        code = (code << 6) | (byte(at + i) & 0x3Fu);
    }
    *index += length;
    *whole = true;
    return code;
}

void append_code(std::uint32_t code, std::string &out)
{
    if (code < 0x80)
        out.push_back(static_cast<char>(code));
    else if (code < 0x800)
    {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
    else if (code < 0x10000)
    {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

struct CodeRange
{
    std::uint32_t first;
    std::uint32_t last;
};

bool in_ranges(std::uint32_t code, const auto &ranges)
{
    return std::any_of(ranges.begin(), ranges.end(), [code](const CodeRange &range)
                       { return code >= range.first && code <= range.last; });
}

// Marks with no width or meaning in a title, dropped: the soft hyphen, the
// combining grapheme joiner, Arabic marks and tatweel, zero-width and bidi
// controls, variation selectors, the BOM.
constexpr std::array<CodeRange, 11> kDropped = {{
    {0x00AD, 0x00AD},
    {0x034F, 0x034F},
    {0x061C, 0x061C},
    {0x0640, 0x0640},
    {0x064B, 0x065F},
    {0x0670, 0x0670},
    {0x200B, 0x200F},
    {0x202A, 0x202E},
    {0x2060, 0x2069},
    {0xFE00, 0xFE0F},
    {0xFEFF, 0xFEFF},
}};
constexpr std::array<CodeRange, 6> kSpaces = {{
    {0x00A0, 0x00A0},
    {0x1680, 0x1680},
    {0x2000, 0x200A},
    {0x202F, 0x202F},
    {0x205F, 0x205F},
    {0x3000, 0x3000},
}};
// Typographic dashes, read as '-'.
constexpr std::array<CodeRange, 2> kDashes = {{{0x2010, 0x2015}, {0x2212, 0x2212}}};
// Separator glyphs, read as '|': ¦ » • │ ┃ ▎ ｜.
constexpr std::array<std::uint32_t, 7> kBars = {0x00A6, 0x00BB, 0x2022, 0x2502,
                                                0x2503, 0x258E, 0xFF5C};

struct Fold
{
    std::uint32_t code; // after lower()
    std::string_view to;
};
// Letters whose fold is not a lowercase letter: ß ı ł ø đ æ œ ħ, the Arabic
// alef forms, alef maksura and teh marbuta. Sorted: binary searched.
constexpr std::array<Fold, 14> kFolds = {{
    {0x00DF, "ss"},
    {0x00E6, "ae"},
    {0x00F8, "o"},
    {0x0111, "d"},
    {0x0127, "h"},
    {0x0131, "i"},
    {0x0142, "l"},
    {0x0153, "oe"},
    {0x0622, "\xD8\xA7"}, // آ → ا
    {0x0623, "\xD8\xA7"}, // أ
    {0x0625, "\xD8\xA7"}, // إ
    {0x0629, "\xD9\x87"}, // ة → ه
    {0x0649, "\xD9\x8A"}, // ى → ي
    {0x0671, "\xD8\xA7"}, // ٱ
}};
constexpr bool folds_sorted()
{
    for (std::size_t i = 1; i < kFolds.size(); ++i)
        if (kFolds[i - 1].code >= kFolds[i].code)
            return false;
    return true;
}
static_assert(folds_sorted());

const Fold *fold_of(std::uint32_t code)
{
    const auto at =
        std::lower_bound(kFolds.begin(), kFolds.end(), code,
                         [](const Fold &fold, std::uint32_t c) { return fold.code < c; });
    return at != kFolds.end() && at->code == code ? &*at : nullptr;
}

std::uint32_t lower(std::uint32_t code)
{
    if (code < 0x80)
        return code >= 'A' && code <= 'Z' ? code + 32 : code;
    if (code >= 0xC0 && code <= 0xDE && code != 0xD7)
        return code + 32;
    if (code == 0x130)
        return 'i';
    if ((code >= 0x100 && code <= 0x137) || (code >= 0x14A && code <= 0x177))
        return code | 1u;
    if ((code >= 0x139 && code <= 0x148) || (code >= 0x179 && code <= 0x17E))
        return code % 2 == 1 ? code + 1 : code;
    if (code == 0x178)
        return 0xFF;
    if (code == 0x386)
        return 0x3AC;
    if (code >= 0x388 && code <= 0x38A)
        return code + 37;
    if (code == 0x38C)
        return 0x3CC;
    if (code == 0x38E || code == 0x38F)
        return code + 63;
    if (code >= 0x391 && code <= 0x3A9 && code != 0x3A2)
        return code + 32;
    if (code == 0x3C2)
        return 0x3C3; // final sigma
    if (code >= 0x400 && code <= 0x40F)
        return code + 80;
    if (code >= 0x410 && code <= 0x42F)
        return code + 32;
    if (code >= 0x660 && code <= 0x669)
        return '0' + (code - 0x660);
    if (code >= 0x6F0 && code <= 0x6F9)
        return '0' + (code - 0x6F0);
    if (code == 0x1E9E)
        return 0xDF;
    return code;
}

// Folded text: what separates two words.
bool separates(std::uint32_t code)
{
    if (code < 0x80)
        return !((code >= 'a' && code <= 'z') || (code >= '0' && code <= '9') ||
                 (code >= 'A' && code <= 'Z'));
    if (code >= 0xA1 && code <= 0xBF)
        return code != 0xAA && code != 0xB5 && code != 0xBA;
    return code == 0xD7 || code == 0xF7 || (code >= 0x2010 && code <= 0x205E) ||
           (code >= 0x2190 && code <= 0x2BFF) || (code >= 0x3001 && code <= 0x303F) ||
           code == 0x05BE || code == 0x05C0 || code == 0x05C3 || code == 0x05F3 || code == 0x05F4 ||
           code == 0x060C || code == 0x061B || code == 0x061F ||
           (code >= 0x066A && code <= 0x066D) || code == 0x06D4 ||
           (code >= 0xFE10 && code <= 0xFE6F) || (code >= 0xFF5F && code <= 0xFF65) ||
           (code >= 0x1F000 && code <= 0x1FAFF);
}

bool is_space(char value)
{
    return value == ' ' || (value >= '\t' && value <= '\r');
}

bool ascii_letters(std::string_view word)
{
    return std::all_of(word.begin(), word.end(), [](char c) { return c >= 'a' && c <= 'z'; });
}

bool is_year(std::string_view word)
{
    if (word.size() != 4 ||
        !std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    return word.substr(0, 2) == "19" || word.substr(0, 2) == "20";
}

// Words of folded text, each with the byte after its end.
template <typename Visit> void for_each_word(std::string_view folded, Visit &&visit)
{
    std::size_t start = std::string_view::npos;
    for (std::size_t index = 0; index < folded.size();)
    {
        const std::size_t at = index;
        bool whole = false;
        const std::uint32_t code = next_code(folded, &index, &whole);
        const bool cut = whole && separates(code);
        if (cut && start != std::string_view::npos)
        {
            if (!visit(folded.substr(start, at - start), at))
                return;
            start = std::string_view::npos;
        }
        else if (!cut && start == std::string_view::npos)
            start = at;
    }
    if (start != std::string_view::npos)
        visit(folded.substr(start), folded.size());
}

void add_word(std::vector<std::string> &out, std::string_view word)
{
    if (std::find(out.begin(), out.end(), word) == out.end())
        out.emplace_back(word);
}

// Sorted: binary searched.
constexpr std::array<std::string_view, 32> kTitleNoise = {
    "1080p", "2160p", "4k",     "720p", "audio",          "cam", "dub",  "dubbed", "dubbing",
    "dv",    "eng",   "fhd",    "hd",   "hdcam",          "hdr", "hevc", "hq",     "lektor",
    "lq",    "multi", "napisy", "sd",   "sinhronizirano", "sub", "subs", "uhd",    "vf",
    "vo",    "vost",  "vostfr", "x264", "x265",
};
static_assert(std::is_sorted(kTitleNoise.begin(), kTitleNoise.end()));
// Noise only inside brackets: "(French)", "[German]".
constexpr std::array<std::string_view, 5> kBracketNoise = {"english", "french", "german", "italian",
                                                           "spanish"};
// Whole bracketed phrases: "[Svensk Text]".
constexpr std::array<std::string_view, 2> kBracketPhrases = {"svensk text", "svenskt tal"};

bool code_word(std::string_view word)
{
    return word.size() >= 2 && word.size() <= 3 && ascii_letters(word);
}

// The dash at `at` in folded text (typographic ones are '-' there): its length, or 0.
std::size_t dash_at(std::string_view text, std::size_t at)
{
    return at < text.size() && text[at] == '-' ? 1 : 0;
}

// The run in capitals in `plain` (plain_text of the name): "EN 4K", never "Ab Cd".
bool capitals(std::string_view plain, std::string_view run)
{
    std::size_t at = 0;
    while (at < plain.size() && (plain[at] == ' ' || static_cast<unsigned char>(plain[at]) >= 0x80))
        ++at;
    const std::string_view written = plain.substr(at, run.size());
    if (written.size() != run.size())
        return false;
    for (std::size_t i = 0; i < run.size(); ++i)
    {
        const char c = written[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z' ? c + 32 : c) != run[i])
            return false;
    }
    return true;
}

// A run of tags in capitals before the first " - ": "XX 4K", "XX-4K", "XX-YY",
// "WORD-XX", "X+". Returns where the separator ends, or 0.
std::size_t tag_run_end(std::string_view folded, std::string_view plain)
{
    for (std::size_t at = 1; at + 1 < folded.size() && at <= 24; ++at)
    {
        const std::size_t dash = folded[at - 1] == ' ' ? dash_at(folded, at) : 0;
        if (dash == 0 || at + dash >= folded.size() || folded[at + dash] != ' ')
            continue;
        std::string_view run = folded.substr(0, at - 1);
        while (!run.empty() && run.back() == ' ')
            run.remove_suffix(1);
        if (run.empty() ||
            run.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789 +-") !=
                std::string_view::npos ||
            !capitals(plain, run))
            return 0;
        if (run.back() == '+')
        {
            const std::string_view word = run.substr(0, run.size() - 1);
            const bool short_word =
                !word.empty() && word.size() <= 3 &&
                word.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") ==
                    std::string_view::npos;
            return short_word ? at + dash + 1 : 0;
        }
        std::vector<std::string_view> words;
        for (std::size_t start = 0; start <= run.size();)
        {
            const std::size_t end = std::min(run.find_first_of(" -", start), run.size());
            if (end > start)
                words.push_back(run.substr(start, end - start));
            start = end + 1;
        }
        const bool tags = words.size() <= 3 &&
                          std::all_of(words.begin(), words.end(), [](std::string_view word)
                                      { return code_word(word) || is_title_noise(word); }) &&
                          std::any_of(words.begin(), words.end(), code_word);
        const bool word_code =
            words.size() == 2 && run.find(' ') == std::string_view::npos && code_word(words[1]);
        return tags || word_code ? at + dash + 1 : 0;
    }
    return 0;
}

struct Token
{
    std::string_view word;
    std::size_t start;
    std::size_t end;
    std::size_t span = std::string_view::npos; // index into the bracket spans
    bool drop = false;
};

struct Span
{
    std::size_t open;
    std::size_t close;
};

// "(...)" and "[...]", not nested.
std::vector<Span> bracket_spans(std::string_view folded)
{
    std::vector<Span> spans;
    for (std::size_t at = 0; at < folded.size(); ++at)
    {
        const char close = folded[at] == '(' ? ')' : folded[at] == '[' ? ']' : '\0';
        if (close == '\0')
            continue;
        const std::size_t end = folded.find(close, at + 1);
        if (end == std::string_view::npos)
            break;
        spans.push_back({at, end});
        at = end;
    }
    return spans;
}

std::optional<std::int64_t> digits_value(std::string_view text)
{
    if (text.empty())
        return std::nullopt;
    std::int64_t value = 0;
    for (const char c : text)
    {
        if (c < '0' || c > '9')
            return std::nullopt;
        const int digit = c - '0';
        if (value > (std::numeric_limits<std::int64_t>::max() - digit) / 10)
            return std::nullopt;
        value = value * 10 + digit;
    }
    if (value <= 0)
        return std::nullopt;
    return value;
}

std::optional<std::int64_t> tmdb_value(JsonField field)
{
    if (field.type == JsonType::string)
        return digits_value(field.text);
    if (field.type != JsonType::number)
        return std::nullopt;
    // "603.0" is whole; "6.5", "-1" and "6e2" are not ids.
    std::string_view text = field.text;
    if (const std::size_t dot = text.find('.'); dot != std::string_view::npos)
    {
        const std::string_view fraction = text.substr(dot + 1);
        if (fraction.empty() || fraction.find_first_not_of('0') != std::string_view::npos)
            return std::nullopt;
        text = text.substr(0, dot);
    }
    return digits_value(text);
}

} // namespace

std::string fold_word(std::string_view text)
{
    const std::string plain = plain_text(text);
    std::string folded;
    folded.reserve(plain.size());
    for (std::size_t index = 0; index < plain.size();)
    {
        const std::size_t at = index;
        bool whole = false;
        const std::uint32_t code = next_code(plain, &index, &whole);
        if (!whole)
            folded.append(plain, at, index - at); // not UTF-8: left as it came
        else if (in_ranges(code, kDropped))
            continue;
        else if (in_ranges(code, kSpaces))
            folded.push_back(' ');
        else if (in_ranges(code, kDashes))
            folded.push_back('-');
        else if (std::find(kBars.begin(), kBars.end(), code) != kBars.end())
            folded.push_back('|');
        else if (const Fold *fold = fold_of(lower(code)))
            folded.append(fold->to);
        else
            append_code(lower(code), folded);
    }
    return folded;
}

void title_words(std::string_view name, std::vector<std::string> &out)
{
    out.clear();
    const std::string folded = fold_word(name);
    for_each_word(folded,
                  [&](std::string_view word, std::size_t)
                  {
                      add_word(out, word);
                      return out.size() < kMaxTitleWords;
                  });
}

std::vector<std::string> title_words(std::string_view name)
{
    std::vector<std::string> out;
    title_words(name, out);
    return out;
}

std::string norm_title(std::string_view name)
{
    std::string norm = fold_word(name);
    norm.erase(std::remove_if(norm.begin(), norm.end(), is_space), norm.end());
    return norm;
}

bool is_title_noise(std::string_view word)
{
    return std::binary_search(kTitleNoise.begin(), kTitleNoise.end(), word);
}

std::string fold_spaced(std::string_view text, std::string_view kept)
{
    const std::string folded = fold_word(text);
    std::string out;
    out.reserve(folded.size());
    bool space = false;
    for (std::size_t index = 0; index < folded.size();)
    {
        const std::size_t at = index;
        bool whole = false;
        const std::uint32_t code = next_code(folded, &index, &whole);
        const bool sign = whole && separates(code) &&
                          !(code < 0x80 && code != ' ' &&
                            kept.find(static_cast<char>(code)) != std::string_view::npos);
        if (sign)
        {
            space = !out.empty();
            continue;
        }
        if (space)
            out.push_back(' ');
        space = false;
        out.append(folded, at, index - at);
    }
    return out;
}

std::vector<std::string> match_words(std::string_view name)
{
    const std::string folded = fold_word(name);
    const std::string_view text = folded;
    const std::vector<Span> spans = bracket_spans(text);
    std::vector<Token> tokens;
    for_each_word(text,
                  [&](std::string_view word, std::size_t end)
                  {
                      Token token{word, end - word.size(), end};
                      for (std::size_t at = 0; at < spans.size(); ++at)
                          if (spans[at].open < token.start && end <= spans[at].close)
                              token.span = at;
                      tokens.push_back(token);
                      return tokens.size() < kMaxTitleWords;
                  });
    const auto inner = [&](const Token &token)
    {
        const Span &span = spans[token.span];
        return fold_spaced(text.substr(span.open + 1, span.close - span.open - 1));
    };
    const std::string plain = plain_text(name);
    const std::size_t run_end = tag_run_end(text, plain);
    bool first = true;
    for (Token &token : tokens)
    {
        token.drop = is_title_noise(token.word) || is_year(token.word) || token.end <= run_end;
        if (token.span != std::string_view::npos && !token.drop)
        {
            const std::string phrase = inner(token);
            token.drop = std::find(kBracketNoise.begin(), kBracketNoise.end(), token.word) !=
                             kBracketNoise.end() ||
                         std::find(kBracketPhrases.begin(), kBracketPhrases.end(), phrase) !=
                             kBracketPhrases.end();
        }
        if (first && !token.drop && code_word(token.word))
        {
            // A prefix when a separator follows: "EN - ", "FR : ", "|PL|", "[DE]". A dash
            // needs a space beside it, so "Ex-Lantern" keeps "ex"; a colon a space on
            // both sides, so "Abc: Lantern" keeps "abc".
            std::size_t at = token.end;
            while (at < text.size() && text[at] == ' ')
                ++at;
            const std::size_t dash = dash_at(text, at);
            const bool spaced =
                at > token.end || (at + dash < text.size() && text[at + dash] == ' ');
            const bool colon =
                at > token.end && at + 1 < text.size() && text[at] == ':' && text[at + 1] == ' ';
            token.drop = colon || (at < text.size() && (text[at] == '|' || text[at] == ']')) ||
                         (dash > 0 && spaced);
        }
        first = first && (is_title_noise(token.word) || is_year(token.word));
    }
    // A trailing bracketed code, often the prefix again: "Lantern Bay (EN)". Capitals only.
    for (auto token = tokens.rbegin(); token != tokens.rend(); ++token)
    {
        if (token->drop)
            continue;
        if (code_word(token->word) && token->span != std::string_view::npos &&
            inner(*token) == token->word)
        {
            std::string upper(token->word);
            for (char &c : upper)
                c = static_cast<char>(c - 32);
            token->drop = plain.find("(" + upper + ")") != std::string::npos ||
                          plain.find("[" + upper + "]") != std::string::npos;
        }
        break;
    }
    std::vector<std::string> all;
    std::vector<std::string> kept;
    for (const Token &token : tokens)
    {
        add_word(all, token.word);
        if (!token.drop)
            add_word(kept, token.word);
    }
    return kept.empty() ? all : kept;
}

std::optional<std::int64_t> parse_tmdb_id(JsonField tmdb, JsonField tmdb_id)
{
    if (const auto id = tmdb_value(tmdb))
        return id;
    return tmdb_value(tmdb_id);
}

void TableDigest::add(std::string_view text)
{
    for (const char c : text)
    {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ull;
    }
    hash ^= 0xFF; // ends each entry: {"ab", "c"} is not {"a", "bc"}
    hash *= 1099511628211ull;
}

void TableDigest::add(std::uint64_t value)
{
    add(std::to_string(value));
}

std::uint64_t title_tables_fingerprint()
{
    TableDigest digest;
    const auto ranges = [&](std::string_view name, const auto &table)
    {
        digest.add(name);
        for (const CodeRange &range : table)
        {
            digest.add(range.first);
            digest.add(range.last);
        }
    };
    const auto words = [&](std::string_view name, const auto &table)
    {
        digest.add(name);
        for (const std::string_view word : table)
            digest.add(word);
    };
    digest.add(kMaxTitleWords);
    ranges("dropped", kDropped);
    ranges("spaces", kSpaces);
    ranges("dashes", kDashes);
    digest.add("bars");
    for (const std::uint32_t code : kBars)
        digest.add(code);
    digest.add("folds");
    for (const Fold &fold : kFolds)
    {
        digest.add(fold.code);
        digest.add(fold.to);
    }
    words("noise", kTitleNoise);
    words("bracket noise", kBracketNoise);
    words("bracket phrases", kBracketPhrases);
    return digest.hash;
}

} // namespace ptv
