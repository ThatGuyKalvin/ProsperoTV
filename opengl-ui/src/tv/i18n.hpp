// ProsperoTV - Menu translations selected from the console language.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace ptv
{
// Call at startup before constructing screens. Unknown languages use English.
void set_console_language(int language);
const char *interface_language();
// 0 follows the console; 1..9 select en/es/fr/de/it/pt/nl/ar/he.
void set_interface_language(unsigned choice);
bool interface_rtl();
// Only presentation text belongs here, never source IDs or provider metadata.
const char *tr(const char *english);
// "context|English": the English after the bar unless a translation is keyed by the whole, for a
// word whose translation depends on where it stands.
const char *tr_in(const char *keyed);
} // namespace ptv
