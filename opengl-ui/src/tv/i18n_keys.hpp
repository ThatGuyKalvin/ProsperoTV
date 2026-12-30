// ProsperoTV - Where the keys of a tr() call come from when the call does not name them.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace ptv
{
// tests/translations_test.cpp reads the sources: every tr(variable) must have a row here, and
// every text its table can give must be translated. Text that is not the app's own (a name, a
// path, a server's words) is shown as it is, never through tr().
struct RegisteredKeys
{
    const char *file;     // where tr() is called, from opengl-ui/
    const char *argument; // its argument: the tokens with a space between them
    unsigned calls;       // how often the file has that call
    const char *source;   // the file with the texts
    // Every string in the source's "table(...)" arguments and body, or in "table = ...;".
    const char *table;
};
constexpr RegisteredKeys kRegisteredKeys[] = {
    {"src/tv/app.cpp", "limit_reason", 1, "src/tv/parental.cpp", "viewing_reason"},
    {"ps5/src/main.cpp", "reason", 2, "src/tv/parental.cpp", "viewing_reason"},
    {"src/tv/messages.cpp", "limit", 1, "src/tv/parental.cpp", "viewing_reason"},
    {"src/tv/messages.cpp", "outcome . error . c_str ( )", 1, "src/tv/backup.cpp", "error ="},
    {"src/tv/messages.cpp", "outcome . error . c_str ( )", 1, "ps5/src/main.cpp", "error ="},
    {"src/tv/messages.cpp", "english", 1, "src/tv/messages.cpp", "kToasts ="},
    {"src/tv/messages.cpp", "corner_key ( state_ . shown )", 1, "src/tv/messages.cpp",
     "corner_key"},
    {"src/tv/messages.cpp", "corner_key ( corner )", 1, "src/tv/messages.cpp", "corner_key"},
    {"src/tv/browse_screen.cpp", "Model :: group_name ( group )", 1, "src/tv/model.cpp",
     "group_name"},
    {"src/tv/playback_osd.cpp", "kPictureLabels [ mode ]", 1, "src/tv/playback_osd.cpp",
     "kPictureLabels ="},
    {"src/tv/playback_osd.cpp", "kSubtitleSizes [ size ]", 1, "src/tv/playback_osd.cpp",
     "kSubtitleSizes ="},
    {"src/tv/playback_osd.cpp", "kSubtitleColors [ color ]", 1, "src/tv/playback_osd.cpp",
     "kSubtitleColors ="},
    {"src/tv/vod_screen.cpp", "kSorts [ sort ]", 1, "src/tv/vod_screen.cpp", "kSorts ="},
    {"src/tv/status_text.cpp", "key -> english", 1, "src/tv/status_text.cpp", "kVod ="},
    {"src/tv/status_text.cpp", "key -> english", 1, "src/tv/status_text.cpp", "kModel ="},
    {"src/tv/status_text.cpp", "key -> title", 1, "src/tv/status_text.cpp", "kNotice ="},
    {"src/tv/status_text.cpp", "key -> body", 1, "src/tv/status_text.cpp", "kNotice ="},
    {"src/tv/persisted_text.cpp", "text . english", 2, "src/tv/persisted_text.cpp", "kOutcomes ="},
    {"src/tv/persisted_text.cpp", "text . english", 2, "src/tv/persisted_text.cpp",
     "kHostErrors ="},
    {"src/tv/persisted_text.cpp", "kSlots [ id - 1 ]", 1, "src/tv/persisted_text.cpp", "kSlots ="},
    {"src/tv/persisted_text.cpp", "kKinds [ kind ]", 1, "src/tv/persisted_text.cpp", "kKinds ="},
    {"src/tv/text_input.cpp", "request . label_key", 1, "src/tv/form_flow.cpp", "kLabels ="},
};

// The same for locale::count() and tr_plural(), given anything but two literals. The wordings must
// be tested elsewhere: status_plurals() gives status_text.cpp's, count()'s callers its own.
struct RegisteredCounts
{
    const char *file;
    const char *call; // the function and its two wordings, as tokens
    unsigned calls;
};
constexpr RegisteredCounts kRegisteredCounts[] = {
    {"src/tv/status_text.cpp", "count ( key -> english , key -> other", 1},
    {"src/tv/status_text.cpp", "tr_plural ( key -> english , key -> other", 1},
    {"src/tv/locale_format.cpp", "tr_plural ( one , other", 1},
};

// tr() of a keyboard request's keys: the texts are the literal title and placeholder of every
// text_request() call, which the tests read; a kLiteralPlaceholder example is shown as it is.
struct RequestKeys
{
    const char *file;
    const char *argument;
    unsigned calls;
};
constexpr RequestKeys kRequestKeys[] = {
    {"src/tv/text_input.cpp", "request . title_key", 1},
    {"src/tv/text_input.cpp", "request . placeholder_key", 1},
    {"src/tv/form_sheet.cpp", "form . request ( step ) . title_key", 1}, // a kept step
    {"src/tv/form_sheet.cpp", "form . request ( ) . title_key", 1},      // the step left on
};

// Where English is saved: each takes its texts from persisted_keys.hpp, none written in place.
struct SavedTexts
{
    const char *source, *table; // as in RegisteredKeys
};
constexpr SavedTexts kSavedTexts[] = {
    {"src/tv/model.cpp", "finish"},
    {"src/tv/model.cpp", "error ="},
    {"src/tv/model_recording.cpp", "finish"},
    {"src/tv/recording.cpp", "result_ ="},
    {"ps5/src/tv_recording.cpp", "error ="},
    {"src/tv/source_hosts.cpp", "failure_text"},
    {"src/tv/source_hosts.cpp", "last_error ="},
    {"src/tv/library.cpp", "name ="},
    {"src/tv/model_library.cpp", "original_source"},
};

// Names: the same in all nine languages, so they need no row in the tables.
constexpr const char *kSameInEveryLanguage[] = {"HDHomeRun", "Xtream"};
} // namespace ptv
