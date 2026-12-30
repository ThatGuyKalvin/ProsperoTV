// ProsperoTV - Numbers, counts, dates and times in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ptv::locale
{
// "55,214" (en, ar, he); "55.214" (es, de, it, pt, nl), es leaves 4 digits alone; "55 214" (fr).
std::string number(std::uint64_t n);
// A wording with its values in place of "%s", "%u" and "%d" in order, or of "%1$s", "%2$s" by
// position; isolated in RTL. Never printf: a wrong or missing placeholder only shows wrong text.
std::string fill(const char *wording, const std::vector<std::string> &values);
// The catalog's plural form for n, with number(n) for "%s". A form may leave the number out, so
// one with more values names them all by position: "%1$s" is the number, "%2$s" more's first.
std::string count(const char *one, const char *other, std::uint64_t n,
                  const std::vector<std::string> &more = {});
// Local console time; 24-hour in every language, Western digits everywhere.
std::string time_of_day(std::int64_t unix);
// "27 Dec", "27. Dez.", "27 déc."; the year is added when it is not now's.
std::string day_month(std::int64_t unix, std::int64_t now = 0);
// day_month, then time_of_day.
std::string date_time(std::int64_t unix, std::int64_t now = 0);
// time_of_day today, "Yesterday", else day_month.
std::string when(std::int64_t unix, std::int64_t now);
// "Updated 10:42", "Updated yesterday", "Updated 27 Dec".
std::string updated(std::int64_t unix, std::int64_t now);
// "List from 10:42", "List from 27 Dec".
std::string list_from(std::int64_t unix, std::int64_t now);
// "25 min", "2 h", "1 h 25 min".
std::string duration(unsigned minutes);
// In Arabic and Hebrew, a formatted value between FSI and PDI, for joining into other text.
std::string isolate(const std::string &value);
// The text without them, to search in.
std::string without_isolates(std::string text);
} // namespace ptv::locale
