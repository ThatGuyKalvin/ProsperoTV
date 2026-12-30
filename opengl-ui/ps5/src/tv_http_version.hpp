// ProsperoTV - Protocol selection for media requests.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <curl/curl.h>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace tv::http
{
// Let curl race QUIC against TCP, and ALPN select HTTP/2 or 1.1 on TCP.
// Plain HTTP providers often reject an unsolicited h2c upgrade.
inline long preferred(std::string_view origin, int features)
{
    if (origin.starts_with("https://"))
    {
        if (features & CURL_VERSION_HTTP3)
            return CURL_HTTP_VERSION_3;
        if (features & CURL_VERSION_HTTP2)
            return CURL_HTTP_VERSION_2TLS;
    }
    return CURL_HTTP_VERSION_1_1;
}

// A provider may close the socket after every segment. Avoid paying the
// QUIC fallback delay each time, even when there is no socket to reuse.
class Versions
{
  public:
    long choose(std::string_view origin, int features, std::int64_t now) const
    {
        for (const auto &entry : entries_)
            if (entry.until > now && entry.origin == origin)
                return entry.version;
        return preferred(origin, features);
    }

    void remember(std::string_view origin, long actual, std::int64_t now)
    {
        if (origin.empty() || actual == CURL_HTTP_VERSION_NONE)
            return;
        const bool fallback = actual == CURL_HTTP_VERSION_1_0 ||
                              (origin.starts_with("https://") && actual != CURL_HTTP_VERSION_3);
        auto *slot = &entries_.front();
        for (auto &entry : entries_)
        {
            if (entry.origin == origin)
            {
                // Don't extend a fallback indefinitely on a busy stream.
                if (entry.version == actual && entry.until > now)
                    return;
                slot = &entry;
                break;
            }
            if (entry.until < slot->until)
                slot = &entry;
        }
        if (fallback)
            *slot = {std::string(origin), actual, now + 60000};
        else if (slot->origin == origin)
            *slot = {};
    }

  private:
    struct Entry
    {
        std::string origin;
        long version = 0;
        std::int64_t until = 0;
    };
    std::array<Entry, 8> entries_{};
};
} // namespace tv::http
