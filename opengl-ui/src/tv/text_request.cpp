// ProsperoTV - Typed text that may be a secret leaves no copy behind.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/text_request.hpp"

#include <openssl/crypto.h>

#include <algorithm>

namespace ptv
{
namespace
{
void (*g_watch)(const std::string &) = nullptr;
}

std::string_view utf8_head(std::string_view text, std::size_t bytes)
{
    if (text.size() <= bytes)
        return text;
    while (bytes > 0 && (static_cast<unsigned char>(text[bytes]) & 0xc0u) == 0x80u)
        --bytes;
    return text.substr(0, bytes);
}

std::string_view utf16_head(std::string_view text, std::size_t units)
{
    std::size_t at = 0;
    while (at < text.size())
    {
        const auto lead = static_cast<unsigned char>(text[at]);
        std::size_t length = lead < 0xc0u ? 1 : lead < 0xe0u ? 2 : lead < 0xf0u ? 3 : 4;
        const std::size_t need = length == 4 ? 2 : 1;
        if (need > units)
            break;
        units -= need;
        at = std::min(text.size(), at + length);
    }
    return text.substr(0, at);
}

void wipe_text(std::string &text)
{
    if (g_watch)
        g_watch(text);
    text.resize(text.capacity()); // the bytes past the end may hold an older text
    OPENSSL_cleanse(text.data(), text.size());
    text.clear();
}

void watch_wipes(void (*watch)(const std::string &text))
{
    g_watch = watch;
}

} // namespace ptv
