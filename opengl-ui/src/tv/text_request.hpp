// ProsperoTV - A question for the system keyboard: what is asked, and how.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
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
};

// The placeholder is an example to copy (an address), not words: never translated.
inline constexpr unsigned kLiteralPlaceholder = 1u;

// The keys are English and are translated where the keyboard opens; 0 characters is the most.
struct TextRequest
{
    std::uint32_t id = 0;
    TextField field = TextField::channel_search;
    const char *title_key = "";
    const char *placeholder_key = "";
    std::string initial;
    bool password = false;
    unsigned max_chars = 0;
    unsigned flags = 0;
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
