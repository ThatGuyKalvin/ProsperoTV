// ProsperoTV - Numbers, counts, dates and times in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/locale_format.hpp"
#include "tv/i18n.hpp"
#include "tv/platform.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace ptv::locale
{
namespace
{
// en, es, fr, de, it, pt, nl, ar, he: interface_language()'s order.
enum Language : unsigned
{
    en,
    es,
    fr,
    de,
    it,
    pt,
    nl,
    ar,
    he,
    languages
};
constexpr const char *kCodes[languages] = {"en", "es", "fr", "de", "it", "pt", "nl", "ar", "he"};

Language language()
{
    const char *code = interface_language();
    for (unsigned at = 0; at < languages; ++at)
        if (std::strcmp(code, kCodes[at]) == 0)
            return static_cast<Language>(at);
    return en;
}

// U+202F NARROW NO-BREAK SPACE: every menu face has it (Locale.TheGroupSeparatorIsInTheMenuFont).
constexpr const char *kFrenchGroup = "\xe2\x80\xaf";
// FSI ... PDI keep a value's direction apart from the RTL text around it.
constexpr const char *kIsolate = "\xe2\x81\xa8", *kPopIsolate = "\xe2\x81\xa9";

// Short month names, CLDR's abbreviated format forms.
constexpr const char *kMonths[languages][12] = {
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"},
    {"ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sept", "oct", "nov", "dic"},
    {"janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août", "sept.", "oct.", "nov.",
     "déc."},
    {"Jan.", "Feb.", "März", "Apr.", "Mai", "Juni", "Juli", "Aug.", "Sept.", "Okt.", "Nov.",
     "Dez."},
    {"gen", "feb", "mar", "apr", "mag", "giu", "lug", "ago", "set", "ott", "nov", "dic"},
    {"jan.", "fev.", "mar.", "abr.", "mai.", "jun.", "jul.", "ago.", "set.", "out.", "nov.",
     "dez."},
    {"jan.", "feb.", "mrt.", "apr.", "mei", "jun.", "jul.", "aug.", "sep.", "okt.", "nov.", "dec."},
    {"يناير", "فبراير", "مارس", "أبريل", "مايو", "يونيو", "يوليو", "أغسطس", "سبتمبر", "أكتوبر",
     "نوفمبر", "ديسمبر"},
    {"ינו׳", "פבר׳", "מרץ", "אפר׳", "מאי", "יוני", "יולי", "אוג׳", "ספט׳", "אוק׳", "נוב׳", "דצמ׳"},
};
// Day, month; then day, month, year.
constexpr const char *kDayMonth[languages][2] = {
    {"%d %s", "%d %s %d"},   {"%d %s", "%d %s %d"}, {"%d %s", "%d %s %d"},
    {"%d. %s", "%d. %s %d"}, {"%d %s", "%d %s %d"}, {"%d de %s", "%d de %s de %d"},
    {"%d %s", "%d %s %d"},   {"%d %s", "%d %s %d"}, {"%d ב%s", "%d ב%s %d"},
};

bool local(std::int64_t unix, std::tm &parts)
{
    return unix >= 0 && platform::calendar_time(static_cast<std::uint64_t>(unix), true, parts);
}
// The local calendar day, counted from 1970.
long day_number(const std::tm &parts)
{
    using namespace std::chrono;
    return sys_days(year(parts.tm_year + 1900) / month(static_cast<unsigned>(parts.tm_mon + 1)) /
                    day(static_cast<unsigned>(parts.tm_mday)))
        .time_since_epoch()
        .count();
}
enum class Day : std::uint8_t
{
    unknown,
    today,
    yesterday,
    other,
};
Day which_day(std::int64_t unix, std::int64_t now)
{
    std::tm then{}, today{};
    if (!local(unix, then) || !local(now, today))
        return Day::unknown;
    const long gap = day_number(today) - day_number(then);
    return gap == 0 ? Day::today : gap == 1 ? Day::yesterday : Day::other;
}
} // namespace

std::string isolate(const std::string &value)
{
    return interface_rtl() && !value.empty() ? kIsolate + value + kPopIsolate : value;
}
std::string without_isolates(std::string text)
{
    // U+2066 to U+2069: E2 81 A6 to E2 81 A9.
    for (std::size_t at = 0; (at = text.find("\xe2\x81", at)) != text.npos;)
        if (at + 2 < text.size() && text[at + 2] >= '\xa6' && text[at + 2] <= '\xa9')
            text.erase(at, 3);
        else
            at += 2;
    return text;
}

std::string number(std::uint64_t n)
{
    const Language at = language();
    const char *group = at == fr ? kFrenchGroup : at == en || at == ar || at == he ? "," : ".";
    std::string digits = std::to_string(n);
    // CLDR's minimum grouping digits: Spanish groups from five digits.
    if (at == es && digits.size() == 4)
        return digits;
    std::string text;
    for (std::size_t i = 0; i < digits.size(); ++i)
    {
        if (i && (digits.size() - i) % 3 == 0)
            text += group;
        text += digits[i];
    }
    return text;
}

std::string fill(const char *wording, const std::vector<std::string> &values)
{
    if (values.empty())
        return wording;
    std::string text;
    std::size_t next = 0;
    for (const char *at = wording; *at; ++at)
    {
        if (at[0] != '%')
        {
            text += *at;
            continue;
        }
        const bool placed = at[1] >= '1' && at[1] <= '9' && at[2] == '$' && at[3] == 's';
        if (at[1] == '%')
        {
            text += '%';
            ++at;
        }
        else if (placed || at[1] == 's' || at[1] == 'u' || at[1] == 'd')
        {
            const auto value = placed ? static_cast<std::size_t>(at[1] - '1') : next++;
            if (value < values.size())
                text += isolate(values[value]);
            at += placed ? 3 : 1;
        }
        else
            text += '%'; // "Zoom 125%"
    }
    return text;
}

std::string count(const char *one, const char *other, std::uint64_t n,
                  const std::vector<std::string> &more)
{
    std::vector<std::string> values{number(n)};
    values.insert(values.end(), more.begin(), more.end());
    return fill(tr_plural(one, other, n).c_str(), values);
}

std::string time_of_day(std::int64_t unix)
{
    std::tm parts{};
    if (!local(unix, parts))
        return {};
    char text[16];
    std::snprintf(text, sizeof(text), "%02d:%02d", parts.tm_hour, parts.tm_min);
    return text;
}

std::string day_month(std::int64_t unix, std::int64_t now)
{
    std::tm parts{}, today{};
    if (!local(unix, parts) || parts.tm_mon < 0 || parts.tm_mon > 11)
        return {};
    const Language at = language();
    const bool year = now > 0 && local(now, today) && today.tm_year != parts.tm_year;
    char text[96];
    std::snprintf(text, sizeof(text), kDayMonth[at][year ? 1 : 0], parts.tm_mday,
                  kMonths[at][parts.tm_mon], parts.tm_year + 1900);
    return text;
}

std::string date_time(std::int64_t unix, std::int64_t now)
{
    const auto date = day_month(unix, now);
    return date.empty() ? date : date + "  " + time_of_day(unix);
}

std::string when(std::int64_t unix, std::int64_t now)
{
    switch (which_day(unix, now))
    {
    case Day::unknown:
        return {};
    case Day::today:
        return time_of_day(unix);
    case Day::yesterday:
        return tr("Yesterday");
    case Day::other:
        break;
    }
    return day_month(unix, now);
}

std::string updated(std::int64_t unix, std::int64_t now)
{
    switch (which_day(unix, now))
    {
    case Day::unknown:
        return {};
    case Day::today:
        return fill(tr("Updated %s"), {time_of_day(unix)});
    case Day::yesterday:
        return tr("Updated yesterday");
    case Day::other:
        break;
    }
    return fill(tr("Updated %s"), {day_month(unix, now)});
}

std::string list_from(std::int64_t unix, std::int64_t now)
{
    const Day day = which_day(unix, now);
    if (day == Day::unknown)
        return {};
    return fill(tr("List from %s"), {day == Day::today ? time_of_day(unix) : day_month(unix, now)});
}

std::string duration(unsigned minutes)
{
    if (minutes < 60)
        return fill(tr("%s min"), {number(minutes)});
    if (minutes % 60 == 0)
        return fill(tr("%s h"), {number(minutes / 60)});
    return fill(tr("%s h %s min"), {number(minutes / 60), number(minutes % 60)});
}
} // namespace ptv::locale
