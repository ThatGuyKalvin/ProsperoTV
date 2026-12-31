// ProsperoTV - The key that finds one live channel's copies across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/channel_copy.hpp"

#include "tv/title_keys.hpp"

#include <algorithm>
#include <array>
#include <numeric>
#include <tuple>
#include <utility>

namespace ptv
{

namespace
{

// Decorations a provider adds to a name, stripped only in brackets or pipes.
constexpr std::array<std::string_view, 4> kProviderTags = {"VIP", "RAW", "BACKUP", "ALT"};

struct QualityTag
{
    std::string_view tag;
    Quality quality;
};
constexpr std::array<QualityTag, 5> kQualityTags = {{
    {"SD", kQualitySd},
    {"HD", kQualityHd},
    {"FHD", kQualityFullHd},
    {"UHD", kQualityUhd},
    {"4K", kQualityUhd},
}};

char upper(char c)
{
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
}

bool space(char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

bool alnum(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool digit(char c)
{
    return c >= '0' && c <= '9';
}

// Spaces, ':', '|' and '-' between a tag and the name.
bool joint(char c)
{
    return space(c) || c == ':' || c == '|' || c == '-';
}

char closer(char open)
{
    return open == '[' ? ']' : open == '(' ? ')' : open == '|' ? '|' : '\0';
}

char opener(char close)
{
    return close == ']' ? '[' : close == ')' ? '(' : close == '|' ? '|' : '\0';
}

bool equals_upper(std::string_view text, std::string_view tag)
{
    return text.size() == tag.size() && std::equal(text.begin(), text.end(), tag.begin(),
                                                   [](char a, char b) { return upper(a) == b; });
}

Quality quality_tag(std::string_view text)
{
    for (const QualityTag &entry : kQualityTags)
        if (equals_upper(text, entry.tag))
            return entry.quality;
    return kQualityAny;
}

std::string_view trimmed(std::string_view text)
{
    while (!text.empty() && space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && space(text.back()))
        text.remove_suffix(1);
    return text;
}

// Codecs and status notes a provider writes into a name.
constexpr std::array<std::string_view, 7> kCodecWords = {"HEVC", "H.265", "H265", "H.264",
                                                         "H264", "X265",  "X264"};
// Folded and spaced: "[Not 24/7]", "[Geo-blocked]".
constexpr std::array<std::string_view, 2> kStatusNotes = {"not 24 7", "geo blocked"};

bool any_of_upper(std::string_view text, const auto &list)
{
    return std::any_of(list.begin(), list.end(),
                       [&](std::string_view entry) { return equals_upper(text, entry); });
}

// "1080p", "576i": 3-4 digits and a scan letter.
bool size_note(std::string_view word)
{
    if (word.size() < 4 || word.size() > 5)
        return false;
    const char scan = upper(word.back());
    return (scan == 'P' || scan == 'I') &&
           std::all_of(word.begin(), word.end() - 1, [](char c) { return digit(c); });
}

// "50FPS", "60fps".
bool fps_note(std::string_view word)
{
    if (word.size() < 5 || word.size() > 6 || !equals_upper(word.substr(word.size() - 3), "FPS"))
        return false;
    return std::all_of(word.begin(), word.end() - 3, [](char c) { return digit(c); });
}

// A word that says how the picture is sent, never which channel it is.
bool note_word(std::string_view word)
{
    return any_of_upper(word, kCodecWords) || size_note(word) || fps_note(word);
}

// "[VIP]", "|RAW|", "(1080p)", "[Not 24/7]", "(HEVC)": out, anywhere.
void strip_bracketed_notes(std::string &text)
{
    for (std::size_t at = 0; at < text.size(); ++at)
    {
        const char close = closer(text[at]);
        if (close == '\0')
            continue;
        const std::size_t end = text.find(close, at + 1);
        if (end == std::string::npos)
            continue;
        const std::string_view inner = trimmed(std::string_view(text).substr(at + 1, end - at - 1));
        if (any_of_upper(inner, kProviderTags) ||
            std::find(kStatusNotes.begin(), kStatusNotes.end(), fold_spaced(inner)) !=
                kStatusNotes.end() ||
            note_word(inner))
            text.replace(at, end + 1 - at, " ");
    }
}

// Bare codec, size and frame-rate words, anywhere: "HEVC", "1080p", "60FPS".
void strip_bare_notes(std::string &text)
{
    std::string kept;
    kept.reserve(text.size());
    for (std::size_t at = 0; at < text.size();)
    {
        std::size_t end = at;
        while (end < text.size() && !space(text[end]))
            ++end;
        const std::string_view word = std::string_view(text).substr(at, end - at);
        if (!word.empty() && !note_word(word))
            kept.append(kept.empty() ? "" : " ").append(word);
        at = end + 1;
    }
    if (!kept.empty())
        text = std::move(kept);
}

// Decorative letters glued to the name (superscript "RAW" after "News") read as their
// own word: a space goes before the run.
std::string split_decoration(std::string_view name)
{
    while (!name.empty() && space(name.back()))
        name.remove_suffix(1);
    std::size_t run = std::string_view::npos;
    for (std::size_t at = 0; at < name.size();)
    {
        const unsigned char lead = static_cast<unsigned char>(name[at]);
        const std::size_t length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        const std::string_view code = name.substr(at, length);
        const std::string plain = lead < 0x80 ? std::string(code) : plain_text(code);
        const bool decorative = lead >= 0x80 && plain.size() == 1 && alnum(plain[0]);
        if (!decorative)
            run = std::string_view::npos;
        else if (run == std::string_view::npos)
            run = at;
        at += length;
    }
    std::string out(name);
    if (run != std::string_view::npos && run > 0 && !space(name[run - 1]))
        out.insert(run, " ");
    return out;
}

// A leading tag: "HD: ", "[FHD] ", "4K ". Strips it and its joint.
bool strip_leading(std::string_view &text, Quality &quality)
{
    std::size_t at = 0;
    const char close = closer(text.empty() ? '\0' : text.front());
    if (close != '\0')
        ++at;
    const std::size_t start = at;
    while (at < text.size() && alnum(text[at]))
        ++at;
    const Quality found = quality_tag(text.substr(start, at - start));
    if (found == kQualityAny)
        return false;
    if (close != '\0')
    {
        if (at >= text.size() || text[at] != close)
            return false;
        ++at;
    }
    else if (at >= text.size() || (!space(text[at]) && text[at] != ':'))
        return false;
    while (at < text.size() && joint(text[at]))
        ++at;
    if (at >= text.size())
        return false; // the name is nothing but the tag
    quality = std::max(quality, found);
    text.remove_prefix(at);
    return true;
}

// ISO 3166-1 alpha-2, every assigned code, plus "uk". Sorted: binary searched.
constexpr std::array<std::string_view, 250> kCountries = {
    "ad", "ae", "af", "ag", "ai", "al", "am", "ao", "aq", "ar", "as", "at", "au", "aw", "ax", "az",
    "ba", "bb", "bd", "be", "bf", "bg", "bh", "bi", "bj", "bl", "bm", "bn", "bo", "bq", "br", "bs",
    "bt", "bv", "bw", "by", "bz", "ca", "cc", "cd", "cf", "cg", "ch", "ci", "ck", "cl", "cm", "cn",
    "co", "cr", "cu", "cv", "cw", "cx", "cy", "cz", "de", "dj", "dk", "dm", "do", "dz", "ec", "ee",
    "eg", "eh", "er", "es", "et", "fi", "fj", "fk", "fm", "fo", "fr", "ga", "gb", "gd", "ge", "gf",
    "gg", "gh", "gi", "gl", "gm", "gn", "gp", "gq", "gr", "gs", "gt", "gu", "gw", "gy", "hk", "hm",
    "hn", "hr", "ht", "hu", "id", "ie", "il", "im", "in", "io", "iq", "ir", "is", "it", "je", "jm",
    "jo", "jp", "ke", "kg", "kh", "ki", "km", "kn", "kp", "kr", "kw", "ky", "kz", "la", "lb", "lc",
    "li", "lk", "lr", "ls", "lt", "lu", "lv", "ly", "ma", "mc", "md", "me", "mf", "mg", "mh", "mk",
    "ml", "mm", "mn", "mo", "mp", "mq", "mr", "ms", "mt", "mu", "mv", "mw", "mx", "my", "mz", "na",
    "nc", "ne", "nf", "ng", "ni", "nl", "no", "np", "nr", "nu", "nz", "om", "pa", "pe", "pf", "pg",
    "ph", "pk", "pl", "pm", "pn", "pr", "ps", "pt", "pw", "py", "qa", "re", "ro", "rs", "ru", "rw",
    "sa", "sb", "sc", "sd", "se", "sg", "sh", "si", "sj", "sk", "sl", "sm", "sn", "so", "sr", "ss",
    "st", "sv", "sx", "sy", "sz", "tc", "td", "tf", "tg", "th", "tj", "tk", "tl", "tm", "tn", "to",
    "tr", "tt", "tv", "tw", "tz", "ua", "ug", "uk", "um", "us", "uy", "uz", "va", "vc", "ve", "vg",
    "vi", "vn", "vu", "wf", "ws", "ye", "yt", "za", "zm", "zw",
};
static_assert(std::is_sorted(kCountries.begin(), kCountries.end()));

bool is_country(std::string_view code)
{
    return std::binary_search(kCountries.begin(), kCountries.end(), code);
}

// What a name's lead tag means. Fitted to the sources seen so far; per-source
// evidence from the grouping layer (4j) takes precedence over these tables.
enum class Lead : std::uint8_t
{
    country,   // UK, US, CA: a country
    dual,      // DE, FR: a language and its country; a country here
    language,  // EN, ARA, AR (Arabic), TM (Tamil), KN (Kannada): never a country
    region,    // EX, SC, AF, NA: never a country
    platform,  // NF, HBO, TV: never a country
    topic,     // 24/7, F1, MU (music): never a country
    package,   // VIP, RAW: never a country
    ambiguous, // IS, SA: out of the key; a country only when the tvg-id's is a reading
};

struct LeadTag
{
    std::string_view tag; // in capitals
    Lead lead;
    std::string_view countries; // the country, or each reading, space-separated
};

// Sorted by tag: binary searched. A two-letter ISO code not listed is a country.
constexpr std::array<LeadTag, 86> kLeadTags = {{
    {"24/7", Lead::topic, ""},        {"A+", Lead::platform, ""},
    {"AF", Lead::region, ""},         {"AFR", Lead::region, ""},
    {"AL", Lead::dual, "al"},         {"AR", Lead::language, ""},
    {"ARA", Lead::language, ""},      {"AT", Lead::country, "at"},
    {"AU", Lead::country, "au"},      {"BA", Lead::dual, "ba"},
    {"BE", Lead::country, "be"},      {"BG", Lead::country, "bg"},
    {"CA", Lead::country, "ca"},      {"CARIB", Lead::region, ""},
    {"CH", Lead::country, "ch"},      {"CY", Lead::country, "cy"},
    {"CZ", Lead::dual, "cz"},         {"D+", Lead::platform, ""},
    {"DE", Lead::dual, "de"},         {"DK", Lead::dual, "dk"},
    {"EN", Lead::language, ""},       {"ENG", Lead::language, ""},
    {"ES", Lead::dual, "es"},         {"EX", Lead::region, ""},
    {"EXYU", Lead::region, ""},       {"F1", Lead::topic, ""},
    {"FI", Lead::dual, "fi"},         {"FR", Lead::dual, "fr"},
    {"FRE", Lead::language, ""},      {"GB", Lead::country, "uk"},
    {"GER", Lead::language, ""},      {"GR", Lead::country, "gr"},
    {"HBO", Lead::platform, ""},      {"HR", Lead::dual, "hr"},
    {"HU", Lead::dual, "hu"},         {"IE", Lead::country, "ie"},
    {"IR", Lead::ambiguous, "ir ie"}, {"IS", Lead::ambiguous, "is il"},
    {"IT", Lead::dual, "it"},         {"ITA", Lead::language, ""},
    {"KN", Lead::language, ""},       {"LAT", Lead::language, ""},
    {"MA", Lead::ambiguous, "ma"},    {"MK", Lead::dual, "mk"},
    {"MO", Lead::ambiguous, "mo"},    {"MU", Lead::topic, ""},
    {"MX", Lead::country, "mx"},      {"NA", Lead::region, ""},
    {"NF", Lead::platform, ""},       {"NL", Lead::dual, "nl"},
    {"NO", Lead::dual, "no"},         {"NORDIC", Lead::region, ""},
    {"NZ", Lead::country, "nz"},      {"OSN", Lead::platform, ""},
    {"PL", Lead::dual, "pl"},         {"POL", Lead::language, ""},
    {"POR", Lead::language, ""},      {"PPV", Lead::topic, ""},
    {"PRIME", Lead::platform, ""},    {"PT", Lead::dual, "pt"},
    {"RAW", Lead::package, ""},       {"RO", Lead::dual, "ro"},
    {"RS", Lead::dual, "rs"},         {"RU", Lead::dual, "ru"},
    {"RUS", Lead::language, ""},      {"SA", Lead::ambiguous, "sa za"},
    {"SC", Lead::region, ""},         {"SCA", Lead::region, ""},
    {"SE", Lead::dual, "se"},         {"SI", Lead::dual, "si"},
    {"SPA", Lead::language, ""},      {"SPT", Lead::topic, ""},
    {"STC", Lead::platform, ""},      {"SW", Lead::ambiguous, "se"},
    {"TM", Lead::language, ""},       {"TR", Lead::dual, "tr"},
    {"TUR", Lead::language, ""},      {"TV", Lead::platform, ""},
    {"UEFA", Lead::topic, ""},        {"UK", Lead::country, "uk"},
    {"US", Lead::country, "us"},      {"USA", Lead::country, "us"},
    {"VIP", Lead::package, ""},       {"VO", Lead::language, ""},
    {"WWE", Lead::topic, ""},         {"ZA", Lead::country, "za"},
}};
constexpr bool lead_readings_fit()
{
    for (const LeadTag &entry : kLeadTags)
        if (entry.countries.size() > kMaxLeadReadings * 3 - 1) // "sa za": 3 per reading
            return false;
    return true;
}
static_assert(lead_readings_fit());

constexpr bool lead_tags_sorted()
{
    for (std::size_t i = 1; i < kLeadTags.size(); ++i)
        if (!(kLeadTags[i - 1].tag < kLeadTags[i].tag))
            return false;
    return true;
}
static_assert(lead_tags_sorted());

bool capital(char c)
{
    return c >= 'A' && c <= 'Z';
}

bool letter(char c)
{
    return (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
}

// "gb" and "uk" are one country in playlists.
std::string country_code(char a, char b)
{
    std::string code{static_cast<char>(a | 0x20), static_cast<char>(b | 0x20)};
    return code == "gb" ? "uk" : code;
}

const LeadTag *lead_tag(std::string_view tag)
{
    const auto at =
        std::lower_bound(kLeadTags.begin(), kLeadTags.end(), tag,
                         [](const LeadTag &entry, std::string_view t) { return entry.tag < t; });
    return at != kLeadTags.end() && at->tag == tag ? &*at : nullptr;
}

// Whether a lead tag in capitals leaves the key, and the country it gives ("" for
// an ambiguous tag the tvg-id's country, `guide`, does not confirm).
bool lead_country(std::string_view tag, std::string_view guide, std::string &country)
{
    const LeadTag *entry = lead_tag(tag);
    if (entry == nullptr)
    {
        if (tag.size() != 2 || !is_country(country_code(tag[0], tag[1])))
            return false;
        country = country_code(tag[0], tag[1]);
        return true;
    }
    switch (entry->lead)
    {
    case Lead::country:
    case Lead::dual:
        country = entry->countries;
        return true;
    case Lead::ambiguous:
        // Out either way, so copies with and without a tvg-id share one key.
        country.clear();
        for (std::size_t at = 0; at + 2 <= entry->countries.size(); at += 3)
            if (!guide.empty() && entry->countries.substr(at, 2) == guide)
                country = guide;
        return true;
    default:
        return false;
    }
}

// A leading country: "UK: ", "uk | ", "UK - ", "UK] ", "[UK] ", "|UK| ", or a run of
// signs and a space (a diamond or a star). Two or three letters in any case that
// lead_country() reads as a country, `guide` the tvg-id's; not all capitals, a
// hyphen needs a space after it.
// `seen`, when empty, gets the tag of the first prefix in that shape, read or not.
bool strip_country(std::string_view &text, std::string_view guide, std::string &country,
                   std::string *seen)
{
    std::size_t at = 0;
    const char close = closer(text.empty() ? '\0' : text.front());
    if (close != '\0')
        ++at;
    const std::size_t code = at;
    while (at < text.size() && at - code < 4 && letter(text[at]))
        ++at;
    const std::size_t length = at - code;
    if (length < 2 || length > 3)
        return false;
    bool capitals = true;
    std::string tag;
    for (std::size_t i = code; i < at; ++i)
    {
        capitals = capitals && capital(text[i]);
        tag.push_back(upper(text[i]));
    }
    if (close != '\0')
    {
        if (at >= text.size() || text[at] != close)
            return false;
        ++at;
    }
    else
    {
        while (at < text.size() && space(text[at]))
            ++at;
        if (at >= text.size())
            return false;
        if (static_cast<unsigned char>(text[at]) >= 0x80)
        {
            // Decorative signs, then a space. Only signs: fold_spaced() leaves nothing
            // of them. ASCII ones other than the above are not separators ("St. ").
            const std::size_t end = text.find(' ', at);
            if (end == std::string_view::npos || !fold_spaced(text.substr(at, end - at)).empty())
                return false;
            at = end;
        }
        else if (text[at] != ':' && text[at] != '|' && text[at] != '-' && text[at] != ']')
            return false;
        else if (text[at] == '-' && !capitals && (at + 1 >= text.size() || text[at + 1] != ' '))
            return false; // "Al-Xyz" is a name; "al - Xyz" and "AL-Xyz" are not
    }
    while (at < text.size() && joint(text[at]))
        ++at;
    if (at >= text.size())
        return false;
    if (seen != nullptr && seen->empty())
        *seen = tag;
    if (!lead_country(tag, guide, country))
        return false; // "EN: ", "XQ: ", "AR: ", "TV: " stay in the key
    text.remove_prefix(at);
    return true;
}

// No-break spaces as plain ones, so the tags after them are read.
void plain_spaces(std::string &text)
{
    for (const std::string_view wide :
         {std::string_view("\xC2\xA0"), std::string_view("\xE2\x80\xAF")})
        for (std::size_t at = text.find(wide); at != std::string::npos; at = text.find(wide, at))
            text.replace(at, wide.size(), " ");
}

// A trailing tag: " FHD", " [4K]", ": HD", or a bare provider tag: " RAW".
bool strip_trailing(std::string_view &text, Quality &quality)
{
    std::size_t end = text.size();
    const char open = opener(text.empty() ? '\0' : text.back());
    if (open != '\0')
        --end;
    std::size_t at = end;
    while (at > 0 && alnum(text[at - 1]))
        --at;
    const Quality found = quality_tag(text.substr(at, end - at));
    const bool tag = open == '\0' && any_of_upper(text.substr(at, end - at), kProviderTags);
    if (found == kQualityAny && !tag)
        return false;
    if (open != '\0')
    {
        if (at == 0 || text[at - 1] != open)
            return false;
        --at;
    }
    else if (at == 0 || (!space(text[at - 1]) && text[at - 1] != ':'))
        return false;
    while (at > 0 && joint(text[at - 1]))
        --at;
    if (at == 0)
        return false;
    quality = std::max(quality, found);
    text = text.substr(0, at);
    return true;
}

// "+1", "+24" or "+" at the end, set aside while the tags are read.
std::string_view timeshift(std::string_view &text)
{
    std::size_t at = text.size();
    while (at > 0 && digit(text[at - 1]) && text.size() - at < 3)
        --at;
    if (at == 0 || text[at - 1] != '+')
        return {};
    const std::string_view rest = trimmed(text.substr(0, at - 1));
    if (rest.empty())
        return {};
    const std::string_view shift = text.substr(at - 1);
    text = rest;
    return shift;
}

// A timeshifted feed: "+1", "+24". Not a bare "+", not after digits only
// ("1+1", "UA: 1+1 HD"), not an age tag ("+18"). The key keeps the text either way.
bool timeshifted(std::string_view rest, std::string_view shift)
{
    if (shift.size() < 2 || shift == "+18")
        return false;
    return std::any_of(rest.begin(), rest.end(), [](char c) { return !digit(c) && !space(c); });
}

std::uint64_t fnv1a(std::string_view text)
{
    std::uint64_t hash = 1469598103934665603ull; // as StableId (iptv_catalog.cpp)
    for (const char c : text)
    {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ull;
    }
    return hash;
}

// What copy_text() saw besides the text.
struct Seen
{
    std::string lead;
    bool timeshift = false;
};

// A name's copy text: `guide` is the tvg-id's country, `base` the text without
// the timeshift.
std::string copy_text(std::string_view name, std::string_view guide, Quality *quality,
                      std::string *country, std::string *base, Seen *seen = nullptr)
{
    std::string plain = plain_text(split_decoration(name));
    plain_spaces(plain);
    strip_bracketed_notes(plain);
    strip_bare_notes(plain);
    std::string_view text = trimmed(plain);
    Quality found = kQualityAny;
    std::string code;
    bool led = false; // a country tag is out
    std::string_view shift;
    const auto country_tag = [&]
    {
        if (led || !strip_country(text, guide, code, seen != nullptr ? &seen->lead : nullptr))
            return false;
        led = true;
        return true;
    };
    // Tags first, then the timeshift, then tags again: "X+1 HD" and "X HD +1" are both "x +1".
    for (;;)
    {
        if (strip_leading(text, found) || country_tag() || strip_trailing(text, found))
            text = trimmed(text);
        else if (shift.empty() && !(shift = timeshift(text)).empty())
            continue;
        else
            break;
    }
    std::string kept(text);
    if (seen != nullptr)
        seen->timeshift = timeshifted(kept, shift);
    if (base != nullptr)
        *base = fold_spaced(kept, "+");
    if (!shift.empty())
        kept.append(" ").append(shift);
    if (quality != nullptr)
        *quality = found;
    if (country != nullptr)
        *country = code;
    return fold_spaced(kept, "+");
}

// Country codes used as generic domains: a tvg-id ending in one gives no country.
// Sorted: binary searched.
constexpr std::array<std::string_view, 15> kGenericDomains = {
    "ai", "am", "cc", "co", "fm", "gg", "io", "la", "ly", "me", "sh", "tk", "to", "tv", "ws",
};
static_assert(std::is_sorted(kGenericDomains.begin(), kGenericDomains.end()));

bool generic_domain(std::string_view code)
{
    return std::binary_search(kGenericDomains.begin(), kGenericDomains.end(), code);
}

// Too little to tell channels apart by name: 2 characters or fewer, or digits only.
bool weak_text(std::string_view text)
{
    std::size_t characters = 0;
    bool digits = true;
    for (const char c : text)
    {
        if (c == ' ')
            continue;
        characters += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
        digits = digits && digit(c);
    }
    return characters <= 2 || digits;
}

// One key's members, by country: one group per known country; the unknowns join it
// when there is exactly one, else form their own group, last.
void add_country_groups(const std::vector<CopyItem> &bucket, std::uint64_t key,
                        std::vector<std::uint32_t> &members, std::vector<CopyGroup> &groups)
{
    std::sort(members.begin(), members.end(),
              [&](std::uint32_t a, std::uint32_t b)
              {
                  const std::string &x = bucket[a].copy.country;
                  const std::string &y = bucket[b].copy.country;
                  const bool xu = x.empty();
                  const bool yu = y.empty();
                  return std::tie(xu, x, a) < std::tie(yu, y, b);
              });
    std::size_t countries = 0;
    for (std::size_t at = 0; at < members.size(); ++at)
    {
        const std::string &country = bucket[members[at]].copy.country;
        if (!country.empty() && (at == 0 || country != bucket[members[at - 1]].copy.country))
            ++countries;
    }
    const std::size_t first = groups.size();
    for (const std::uint32_t member : members)
    {
        const std::string &country =
            countries == 1 ? bucket[members.front()].copy.country : bucket[member].copy.country;
        if (groups.size() == first || groups.back().country != country)
            groups.push_back({key, country, {}});
        groups.back().members.push_back(member);
    }
    for (std::size_t at = first; at < groups.size(); ++at)
        std::sort(groups[at].members.begin(), groups[at].members.end());
}


// A weak key's members, split: one part per source, parts joined by equal tvg-ids
// or one known country. Ordered by their smallest source.
std::vector<std::vector<std::uint32_t>> weak_parts(const std::vector<CopyItem> &bucket,
                                                   const std::vector<std::uint32_t> &run)
{
    std::vector<std::size_t> root(run.size());
    std::iota(root.begin(), root.end(), std::size_t{0});
    const auto find = [&](std::size_t at)
    {
        while (root[at] != at)
            at = root[at] = root[root[at]];
        return at;
    };
    std::vector<std::string> ids;
    ids.reserve(run.size());
    for (const std::uint32_t member : run)
        ids.push_back(lowered_tvg_id(bucket[member].tvg_id));
    for (std::size_t a = 0; a < run.size(); ++a)
        for (std::size_t b = a + 1; b < run.size(); ++b)
            if (bucket[run[a]].source == bucket[run[b]].source ||
                (!ids[a].empty() && ids[a] == ids[b]) ||
                (!bucket[run[a]].copy.country.empty() &&
                 bucket[run[a]].copy.country == bucket[run[b]].copy.country))
            {
                const std::size_t x = find(a);
                const std::size_t y = find(b);
                root[std::max(x, y)] = std::min(x, y);
            }
    std::vector<std::vector<std::uint32_t>> parts;
    std::vector<std::uint32_t> smallest;
    std::vector<std::size_t> part_of(run.size(), 0);
    for (std::size_t at = 0; at < run.size(); ++at)
    {
        const std::size_t top = find(at);
        if (top == at)
        {
            part_of[at] = parts.size();
            parts.emplace_back();
            smallest.push_back(bucket[run[at]].source);
        }
        const std::size_t part = part_of[top];
        parts[part].push_back(run[at]);
        smallest[part] = std::min(smallest[part], bucket[run[at]].source);
    }
    std::vector<std::size_t> rank(parts.size());
    std::iota(rank.begin(), rank.end(), std::size_t{0});
    std::sort(rank.begin(), rank.end(),
              [&](std::size_t a, std::size_t b) { return smallest[a] < smallest[b]; });
    std::vector<std::vector<std::uint32_t>> sorted;
    sorted.reserve(parts.size());
    for (const std::size_t at : rank)
        sorted.push_back(std::move(parts[at]));
    return sorted;
}

// Signs at either end of a row that is a divider or a category header: "#####",
// "===== News =====", "▼•●• News •●• ▼". Not brackets, pipes or '+'.
constexpr std::size_t kRowSigns = 2; // at each end, at least
constexpr std::string_view kNotSigns = "()[]{}|+";

// Signs at the start of `text`, spaces between them aside; `back` reads from the end.
std::size_t sign_run(std::string_view text, bool back)
{
    std::size_t signs = 0;
    while (!text.empty())
    {
        std::size_t length = 1;
        if (back)
            while (length < text.size() && length < 4 &&
                   (static_cast<unsigned char>(text[text.size() - length]) & 0xC0) == 0x80)
                ++length;
        else
        {
            const unsigned char lead = static_cast<unsigned char>(text.front());
            length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        }
        length = std::min(length, text.size());
        const std::string_view code =
            back ? text.substr(text.size() - length) : text.substr(0, length);
        if (length == 1 && space(code[0]))
            ; // between signs
        else if (length == 1 ? alnum(code[0]) || kNotSigns.find(code[0]) != std::string_view::npos
                             : !fold_spaced(code).empty())
            break;
        else
            ++signs;
        if (back)
            text.remove_suffix(length);
        else
            text.remove_prefix(length);
    }
    return signs;
}

// A divider or a category header, never a channel.
bool decoration_row(std::string_view name, std::string_view base)
{
    return base.empty() ||
           (sign_run(name, false) >= kRowSigns && sign_run(name, true) >= kRowSigns);
}

} // namespace

std::string channel_copy_text(std::string_view name, Quality *quality, std::string *country)
{
    return copy_text(name, {}, quality, country, nullptr);
}

namespace
{

CopyName copy_name(Seen &&seen)
{
    CopyName out;
    out.timeshift = seen.timeshift;
    if (seen.lead.empty())
        return out;
    const LeadTag *entry = lead_tag(seen.lead);
    if (entry != nullptr && !entry->countries.empty())
        out.readings = entry->countries;
    else if (seen.lead.size() == 2 && is_country(country_code(seen.lead[0], seen.lead[1])))
        out.readings = country_code(seen.lead[0], seen.lead[1]);
    out.lead = std::move(seen.lead);
    return out;
}

} // namespace

CopyName channel_copy_name(std::string_view name)
{
    Seen seen;
    copy_text(name, {}, nullptr, nullptr, nullptr, &seen);
    return copy_name(std::move(seen));
}

std::string tvg_country(std::string_view tvg_id)
{
    std::string_view id = tvg_id.substr(0, tvg_id.find('@')); // "harbour.uk@East"
    id = trimmed(id);
    const std::size_t dot = id.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 3 != id.size() || !letter(id[dot + 1]) ||
        !letter(id[dot + 2]))
        return {};
    std::string code = country_code(id[dot + 1], id[dot + 2]);
    return is_country(code) && !generic_domain(code) ? code : std::string();
}

CopyKey channel_copy_key(std::string_view name, std::string_view tvg_id, CopyName *facts)
{
    CopyKey key;
    std::string tvg = tvg_country(tvg_id);
    std::string base;
    Seen seen;
    const std::string text = copy_text(name, tvg, &key.quality, &key.country, &base,
                                       facts != nullptr ? &seen : nullptr);
    if (facts != nullptr)
        *facts = copy_name(std::move(seen));
    key.key = fnv1a(text);
    key.weak = weak_text(base);
    if (decoration_row(name, base))
    {
        key.key = 0;
        key.lone = true;
    }
    // A known tvg-id country wins: some lists prefix local channels with a state
    // ("CA: ") while their tvg-ids say ".us".
    if (!tvg.empty())
        key.country = std::move(tvg);
    return key;
}

std::string lowered_tvg_id(std::string_view tvg_id)
{
    std::string id(trimmed(tvg_id));
    for (char &c : id)
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    return id;
}

bool same_copy(const CopyKey &a, const CopyKey &b)
{
    return !a.lone && !b.lone && a.key == b.key &&
           (a.country.empty() || b.country.empty() || a.country == b.country);
}

std::vector<CopyGroup> copy_groups(const std::vector<CopyItem> &bucket)
{
    std::vector<std::uint32_t> order(bucket.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b)
              { return std::tie(bucket[a].copy.key, a) < std::tie(bucket[b].copy.key, b); });
    std::vector<CopyGroup> groups;
    std::vector<std::uint32_t> run;
    for (std::size_t start = 0; start < order.size();)
    {
        const std::uint64_t key = bucket[order[start]].copy.key;
        std::size_t end = start;
        while (end < order.size() && bucket[order[end]].copy.key == key)
            ++end;
        run.clear();
        for (std::size_t at = start; at < end; ++at)
            if (bucket[order[at]].copy.lone)
                groups.push_back({key, bucket[order[at]].copy.country, {order[at]}});
            else
                run.push_back(order[at]);
        start = end;
        if (run.empty())
            continue;
        if (!bucket[run.front()].copy.weak)
            add_country_groups(bucket, key, run, groups);
        else
            for (std::vector<std::uint32_t> &part : weak_parts(bucket, run))
                add_country_groups(bucket, key, part, groups);
    }
    return groups;
}

std::uint64_t copy_tables_fingerprint()
{
    TableDigest digest;
    const auto words = [&](std::string_view name, const auto &table)
    {
        digest.add(name);
        for (const std::string_view word : table)
            digest.add(word);
    };
    words("provider tags", kProviderTags);
    digest.add("quality tags");
    for (const QualityTag &entry : kQualityTags)
    {
        digest.add(entry.tag);
        digest.add(static_cast<std::uint64_t>(entry.quality));
    }
    words("codecs", kCodecWords);
    words("status notes", kStatusNotes);
    words("countries", kCountries);
    words("generic domains", kGenericDomains);
    digest.add("decoration rows");
    digest.add(static_cast<std::uint64_t>(kRowSigns));
    digest.add(kNotSigns);
    digest.add("lead tags");
    for (const LeadTag &entry : kLeadTags)
    {
        digest.add(entry.tag);
        digest.add(static_cast<std::uint64_t>(entry.lead));
        digest.add(entry.countries);
    }
    return digest.hash;
}

} // namespace ptv
