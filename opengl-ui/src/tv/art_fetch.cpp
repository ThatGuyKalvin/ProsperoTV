// ProsperoTV - Artwork downloads: a pool of connections, the failure classes, the failure cache.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_fetch.hpp"
#include "tv/platform.hpp"

#include <algorithm>
#include <cstring>

namespace ptv
{
namespace
{
bool starts(std::span<const std::uint8_t> bytes, std::string_view with)
{
    return bytes.size() >= with.size() && std::memcmp(bytes.data(), with.data(), with.size()) == 0;
}
bool starts_folded(std::span<const std::uint8_t> bytes, std::string_view with)
{
    if (bytes.size() < with.size())
        return false;
    for (std::size_t i = 0; i < with.size(); ++i)
    {
        auto c = bytes[i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<std::uint8_t>(c - 'A' + 'a');
        if (c != static_cast<std::uint8_t>(with[i]))
            return false;
    }
    return true;
}
bool space(std::uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

struct Receive
{
    std::vector<std::uint8_t> *bytes;
    std::size_t max_bytes;
    std::size_t cap = 0; // 0 until the first three bytes are in
    bool too_large = false;
};
// The cap follows the first bytes: a JPEG may be larger than anything else.
bool receive(void *context, const std::uint8_t *data, std::size_t size)
{
    auto &into = *static_cast<Receive *>(context);
    auto &bytes = *into.bytes;
    if (into.cap == 0 && bytes.size() + size >= 3)
    {
        std::uint8_t head[3];
        for (std::size_t i = 0; i < 3; ++i)
            head[i] = i < bytes.size() ? bytes[i] : data[i - bytes.size()];
        const bool jpeg = head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff;
        into.cap = jpeg ? into.max_bytes : std::min(into.max_bytes, kArtOtherCap);
    }
    const auto cap = into.cap != 0 ? into.cap : into.max_bytes;
    if (size > cap - std::min(cap, bytes.size()))
    {
        into.too_large = true;
        return false;
    }
    bytes.insert(bytes.end(), data, data + size);
    return true;
}
bool cancelled(const iptv::http::RequestControl *control)
{
    return control && control->cancelled && control->cancelled(control->context);
}
FetchClass by_status(int status)
{
    if (status == 404 || status == 410)
        return FetchClass::not_found;
    if (status == 429 || status >= 500)
        return FetchClass::transient;
    if (status >= 400)
        return FetchClass::refused;
    return FetchClass::transient;
}
FetchClass by_body(std::span<const std::uint8_t> bytes)
{
    switch (sniff_art(bytes))
    {
    case ArtFormat::jpeg:
    case ArtFormat::png:
        return FetchClass::ok;
    case ArtFormat::unsupported:
        return FetchClass::unsupported;
    case ArtFormat::text:
    case ArtFormat::unknown:
        break;
    }
    return FetchClass::transient; // an error page, or bytes that may be one
}
} // namespace

ArtFormat sniff_art(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff)
        return ArtFormat::jpeg;
    if (starts(bytes, "\x89PNG\r\n\x1a\n"))
        return ArtFormat::png;
    if (starts(bytes, "GIF8") ||
        (bytes.size() >= 12 && starts(bytes, "RIFF") && starts(bytes.subspan(8), "WEBP")))
        return ArtFormat::unsupported;
    auto rest = bytes;
    if (starts(rest, "\xef\xbb\xbf"))
        rest = rest.subspan(3);
    while (!rest.empty() && space(rest[0]))
        rest = rest.subspan(1);
    if (starts_folded(rest, "<svg"))
        return ArtFormat::unsupported;
    if (starts_folded(rest, "<?xml"))
    {
        const auto window = rest.first(std::min<std::size_t>(rest.size(), 1024));
        for (std::size_t i = 0; i + 4 <= window.size(); ++i)
            if (starts_folded(window.subspan(i), "<svg"))
                return ArtFormat::unsupported;
        return ArtFormat::text;
    }
    if (rest.empty())
        return ArtFormat::unknown;
    if (rest[0] == '<')
        return ArtFormat::text;
    const auto window = rest.first(std::min<std::size_t>(rest.size(), 512));
    for (const auto c : window)
        if (c < 0x20 && !space(c))
            return ArtFormat::unknown;
    return ArtFormat::text;
}

ArtFetcher::~ArtFetcher()
{
    close_idle();
}
void ArtFetcher::close_idle()
{
    std::vector<platform::ArtConnection *> idle;
    {
        const std::lock_guard lock(mutex_);
        idle.swap(idle_);
    }
    for (auto *connection : idle)
        platform::art_connection_close(connection);
}
void ArtFetcher::set_suspended(bool suspended)
{
    {
        const std::lock_guard lock(mutex_);
        suspended_ = suspended;
    }
    if (suspended)
        close_idle();
}
platform::ArtConnection *ArtFetcher::borrow()
{
    {
        const std::lock_guard lock(mutex_);
        ++lent_;
        if (!idle_.empty())
        {
            auto *connection = idle_.back();
            idle_.pop_back();
            return connection;
        }
    }
    auto *connection = platform::art_connection_open();
    if (!connection)
    {
        const std::lock_guard lock(mutex_);
        --lent_;
    }
    return connection;
}
void ArtFetcher::give_back(platform::ArtConnection *connection)
{
    {
        const std::lock_guard lock(mutex_);
        --lent_;
        if (!suspended_ && idle_.size() < kHandles)
        {
            idle_.push_back(connection);
            return;
        }
    }
    platform::art_connection_close(connection);
}

ImageFetch fetch_image(ArtFetcher &fetcher, const char *url, std::vector<std::uint8_t> *bytes,
                       std::size_t max_bytes, const iptv::http::RequestControl *control)
{
    bytes->clear();
    if (url == nullptr || !iptv::http::IsSupportedPlaylistUrl(url))
        return {FetchClass::refused, 0};
    auto *connection = fetcher.borrow();
    if (!connection)
        return {FetchClass::transient, 0};
    Receive into{bytes, max_bytes};
    const auto transfer = platform::art_transfer(connection, url, kArtConnectTimeoutMs,
                                                 kArtTimeoutMs, receive, &into, control);
    fetcher.give_back(connection);
    using End = platform::ArtTransfer::End;
    ImageFetch result{FetchClass::transient, transfer.http_status,
                      transfer.end == End::done || transfer.end == End::stopped, transfer.sized};
    if (transfer.end == End::cancelled || cancelled(control))
        result.cls = FetchClass::cancelled;
    else if (transfer.end == End::stopped && into.too_large)
        result.cls = FetchClass::too_large;
    else if (transfer.end == End::done)
        result.cls =
            transfer.http_status == 200 ? by_body(*bytes) : by_status(transfer.http_status);
    if (result.cls != FetchClass::ok)
        bytes->clear();
    return result;
}

std::vector<ArtAttempt> fetch_art(ArtFetcher &fetcher, const std::string &url,
                                  const std::string &fetch_url, bool skip_rewrite,
                                  std::vector<std::uint8_t> *bytes, std::size_t max_bytes,
                                  const iptv::http::RequestControl *control)
{
    std::vector<ArtAttempt> attempts;
    if (fetch_url != url && !skip_rewrite)
    {
        attempts.push_back(
            {fetch_url, fetch_image(fetcher, fetch_url.c_str(), bytes, max_bytes, control)});
        if (attempts.back().fetch.cls != FetchClass::not_found)
            return attempts;
    }
    attempts.push_back({url, fetch_image(fetcher, url.c_str(), bytes, max_bytes, control)});
    return attempts;
}

bool NegativeCache::persists(FetchClass cls)
{
    return cls == FetchClass::not_found || cls == FetchClass::unsupported ||
           cls == FetchClass::too_large || cls == FetchClass::decode_failed;
}
namespace
{
std::uint64_t wait_s(FetchClass cls, unsigned failures)
{
    constexpr std::uint64_t minute = 60, hour = 60 * minute, day = 24 * hour;
    switch (cls)
    {
    case FetchClass::transient:
        return failures <= 1 ? minute : 10 * minute;
    case FetchClass::refused:
        return 10 * minute;
    case FetchClass::decode_failed:
        return failures <= 1 ? hour : day;
    case FetchClass::not_found:
    case FetchClass::unsupported:
    case FetchClass::too_large:
        return day;
    case FetchClass::ok:
    case FetchClass::cancelled:
        break;
    }
    return 0;
}
} // namespace
void NegativeCache::record(std::string_view url, FetchClass cls, std::uint64_t now,
                           std::uint64_t source, bool answered)
{
    if (cls == FetchClass::ok || cls == FetchClass::cancelled)
        return;
    std::string key(url);
    auto found = entries_.find(key);
    if (found == entries_.end())
    {
        if (entries_.size() >= kCapacity)
            erase(entries_.find(order_.back()));
        order_.push_front(key);
        found = entries_.emplace(std::move(key), Slot{{}, order_.begin()}).first;
    }
    else
        order_.splice(order_.begin(), order_, found->second.at);
    auto &entry = found->second.entry;
    // No answer at all (an outage) never lengthens the wait.
    const bool outage = cls == FetchClass::transient && !answered;
    if (!outage || entry.cls != cls)
        entry.failures = entry.cls == cls ? entry.failures + 1 : outage ? 0 : 1;
    entry.cls = cls;
    entry.source = source;
    entry.until = now + wait_s(cls, outage ? 1 : entry.failures);
}
void NegativeCache::remember(std::string_view url, FetchClass cls, std::uint64_t until,
                             unsigned failures, std::uint64_t source)
{
    if (cls == FetchClass::ok || cls == FetchClass::cancelled)
        return;
    record(url, cls, 0, source);
    auto &entry = entries_.find(std::string(url))->second.entry;
    entry.until = until;
    entry.failures = failures;
}
std::optional<FetchClass> NegativeCache::blocked(std::string_view url, std::uint64_t now)
{
    const auto found = entries_.find(std::string(url));
    if (found == entries_.end())
        return std::nullopt;
    order_.splice(order_.begin(), order_, found->second.at);
    if (now < found->second.entry.until)
        return found->second.entry.cls;
    return std::nullopt;
}
const NegativeCache::Entry *NegativeCache::find(std::string_view url) const
{
    const auto found = entries_.find(std::string(url));
    return found == entries_.end() ? nullptr : &found->second.entry;
}
void NegativeCache::erase(std::unordered_map<std::string, Slot>::iterator found)
{
    order_.erase(found->second.at);
    entries_.erase(found);
}
void NegativeCache::forget(std::string_view url)
{
    if (const auto found = entries_.find(std::string(url)); found != entries_.end())
        erase(found);
}
void NegativeCache::network_returned()
{
    for (auto at = entries_.begin(); at != entries_.end();)
        if (at->second.entry.cls == FetchClass::transient)
        {
            order_.erase(at->second.at);
            at = entries_.erase(at);
        }
        else
            ++at;
}
void NegativeCache::clear_source(std::uint64_t source)
{
    for (auto at = entries_.begin(); at != entries_.end();)
        if (at->second.entry.source == source)
        {
            order_.erase(at->second.at);
            at = entries_.erase(at);
        }
        else
            ++at;
}
} // namespace ptv
