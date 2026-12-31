// ProsperoTV - Menu translations selected from the console language.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace ptv
{
// Call at startup before constructing screens. Unknown languages use English.
void set_console_language(int language);
const char *interface_language();
// 0 follows the console; 1..9 select en/es/fr/de/it/pt/nl/ar/he.
void set_interface_language(unsigned choice);
bool interface_rtl();
// Only presentation text belongs here, never source IDs or provider metadata.
// "context|English" keys one English word used two ways ("result tag|Series", a singular
// elsewhere); English shows what follows the bar.
const char *tr(const char *english);

// CLDR's plural categories, for whole numbers.
enum class Plural : std::uint8_t
{
    zero,
    one,
    two,
    few,
    many,
    other,
};
// n's category in a language ("en".."he"); unknown languages count as English.
Plural plural_of(const char *language, std::uint64_t n);
// The interface language's form for n from translations_plural.inc; English one or other else.
std::string tr_plural(const char *one, const char *other, std::uint64_t n);
} // namespace ptv
