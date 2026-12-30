// ProsperoTV - A question for the system keyboard: what is asked, and how.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/status_codes.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ptv
{

// What the answer fills.
enum class TextField : std::uint8_t
{
    channel_search,
    vod_search,
    guide_url,
    guide_mapping,
    parent_pin,
    folder_name,
    channel_name,
    share_address,
    share_fingerprint,
    // A source's form (FormFlow), one per step.
    source_url,
    xtream_server,
    xtream_user,
    xtream_password,
    portal_url,
    portal_mac,
    tv_address,
    tv_user,
    tv_password,
    http_user_agent,
    http_referrer,
    http_header,
    server_address,
};

// The console keyboard's limits (iptv_ime.h, checked in text_input.cpp): UTF-16 units of a
// title and of an answer, and bytes of a phone's search.
inline constexpr unsigned kKeyboardTitleUnits = 47u;
inline constexpr unsigned kKeyboardTextUnits = 255u;
inline constexpr unsigned kSearchBytes = 39u * 4u + 1u;

// The placeholder is an example to copy (an address), not words: never translated.
inline constexpr unsigned kLiteralPlaceholder = 1u;

// The keys are English and are translated where the keyboard opens; 0 characters is the most.
struct TextRequest
{
    std::uint32_t id = 0;
    TextField field = TextField::channel_search;
    const char *title_key = "";
    const char *placeholder_key = "";
    const char *label_key = ""; // the field's short name, said with a refusal
    std::string initial;
    bool password = false;
    unsigned max_chars = 0;
    unsigned flags = 0;
    // The last answer was refused: "label: reason" in place of the title.
    std::optional<NoticeCode> problem;
};

inline TextRequest text_request(TextField field, const char *title_key, const char *placeholder_key,
                                std::string initial = {}, unsigned max_chars = 0,
                                unsigned flags = 0)
{
    TextRequest request;
    request.field = field;
    request.title_key = title_key;
    request.placeholder_key = placeholder_key;
    request.initial = std::move(initial);
    request.max_chars = max_chars;
    request.flags = flags;
    return request;
}

// The longest start of text within bytes, or within units UTF-16 units (the console's
// keyboard counts those), that ends between characters.
std::string_view utf8_head(std::string_view text, std::size_t bytes);
std::string_view utf16_head(std::string_view text, std::size_t units);

// Zeroes the text where it lies, spare capacity too, and empties it.
void wipe_text(std::string &text);
// Tests only: sees each text just before it is wiped. Null stops watching.
void watch_wipes(void (*watch)(const std::string &text));

} // namespace ptv
