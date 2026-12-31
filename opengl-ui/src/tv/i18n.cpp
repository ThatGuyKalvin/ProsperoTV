// ProsperoTV - A shared, immutable menu translation catalogue.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <span>
#include <string_view>

namespace ptv
{
namespace
{
std::atomic<unsigned> selected{0};
unsigned console_index = 0;
constexpr bool kRtlReady = true;
constexpr const char *codes[] = {"en", "es", "fr", "de", "it", "pt", "nl", "ar", "he"};
} // namespace

void set_console_language(int language)
{
    // SystemService's public language IDs, including regional variants:
    // OpenOrbis/include/orbis/_types/sys_service.h (OrbisSystemParamLanguage).
    unsigned index = 0;
    switch (language)
    {
    case 3:
    case 20:
        index = 1;
        break;
    case 2:
    case 22:
        index = 2;
        break;
    case 4:
        index = 3;
        break;
    case 5:
        index = 4;
        break;
    case 7:
    case 17:
        index = 5;
        break;
    case 6:
        index = 6;
        break;
    case 21:
        index = kRtlReady ? 7 : 0;
        break;
    default:
        break;
    }
    console_index = index;
    selected.store(index);
}

void set_interface_language(unsigned choice)
{
    const unsigned index = choice ? choice - 1 : console_index;
    selected.store(index < 9 && (index < 7 || kRtlReady) ? index : 0);
}
bool interface_rtl()
{
    return selected.load() >= 7;
}

const char *interface_language()
{
    return codes[selected.load()];
}

const char *tr(const char *english)
{
    const unsigned index = selected.load();
    if (!english)
        return "";
    const char *bar = std::strchr(english, '|');
    const char *shown = bar != nullptr ? bar + 1 : english; // past a context
    if (!index)
        return shown;
    if (index >= 7)
    {
        static const std::map<std::string_view, std::array<const char *, 2>, std::less<>>
            rtl_entries = {
#include "tv/translations_rtl.inc"
            };
        const auto found = rtl_entries.find(english);
        return found == rtl_entries.end() ? shown : found->second[index - 7];
    }
    static const std::map<std::string_view, std::array<const char *, 6>, std::less<>> entries = {
#include "tv/translations.inc"
#include "tv/translations_share.inc"
    };
    const auto found = entries.find(english);
    if (found == entries.end())
        return shown;
    const auto text = found->second[index - 1];
    return text && *text ? text : shown;
}

Plural plural_of(const char *language, std::uint64_t n)
{
    const std::string_view code = language ? language : "";
    const std::uint64_t tens = n % 100;
    if (code == "fr" || code == "pt")
        return n <= 1 ? Plural::one : Plural::other;
    if (code == "he")
        return n == 1 ? Plural::one : n == 2 ? Plural::two : Plural::other;
    if (code == "ar")
        return n == 0                    ? Plural::zero
               : n == 1                  ? Plural::one
               : n == 2                  ? Plural::two
               : tens >= 3 && tens <= 10 ? Plural::few
               : tens >= 11              ? Plural::many
                                         : Plural::other;
    return n == 1 ? Plural::one : Plural::other;
}

namespace
{
struct PluralEntry
{
    const char *one, *other;
    std::array<const char *, 8> forms; // es, fr, de, it, pt, nl, ar, he; "|" between forms
};
const PluralEntry kPlurals[] = {
#include "tv/translations_plural.inc"
};
// Each language's forms, in the order the catalog lists them.
constexpr Plural kOneOther[] = {Plural::one, Plural::other};
constexpr Plural kArabic[] = {Plural::zero, Plural::one,  Plural::two,
                              Plural::few,  Plural::many, Plural::other};
constexpr Plural kHebrew[] = {Plural::one, Plural::two, Plural::other};
} // namespace

std::string tr_plural(const char *one, const char *other, std::uint64_t n)
{
    const char *language = interface_language();
    const Plural category = plural_of(language, n);
    const char *english = category == Plural::one ? one : other;
    const unsigned index = selected.load();
    if (!index || !other)
        return english ? english : "";
    for (const auto &entry : kPlurals)
    {
        if (std::strcmp(entry.other, other) != 0)
            continue;
        const std::string_view forms = entry.forms[index - 1];
        const std::span<const Plural> order = index == 7   ? std::span<const Plural>(kArabic)
                                              : index == 8 ? std::span<const Plural>(kHebrew)
                                                           : std::span<const Plural>(kOneOther);
        std::size_t start = 0;
        for (const Plural form : order)
        {
            const auto end = std::min(forms.find('|', start), forms.size());
            if (form == category || form == Plural::other)
                return std::string(forms.substr(start, end - start));
            start = end + 1;
        }
        break;
    }
    return english ? english : "";
}
} // namespace ptv
