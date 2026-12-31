// ProsperoTV - Artwork downloads: a pool of connections, the failure classes, the failure cache.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "iptv_http.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ptv
{
namespace platform
{
struct ArtConnection;
}

// How a picture's download ended. decode_failed comes from decoding, not from here.
enum class FetchClass : std::uint8_t
{
    ok,
    transient,   // connect, DNS, timeout, reset, 5xx, 429, an error page with a 200, unknown bytes
    refused,     // 400, 401, 403 and any other 4xx but 404 and 410
    not_found,   // 404, 410
    unsupported, // GIF, WebP or SVG
    too_large,   // over the byte cap
    cancelled,   // let go: nothing is recorded
    decode_failed, // JPEG or PNG bytes that do not decode
};
struct ImageFetch
{
    FetchClass cls = FetchClass::transient;
    int http_status = 0;
    bool answered = false; // the server answered: not a connect, DNS, timeout or reset failure
    bool sized = true;     // the answer said its Content-Length
};

inline constexpr std::size_t kArtJpegCap = 4u * 1024u * 1024u;
inline constexpr std::size_t kArtOtherCap = 2u * 1024u * 1024u;
inline constexpr unsigned kArtConnectTimeoutMs = 4000;
inline constexpr unsigned kArtTimeoutMs = 8000;

// What the first bytes are.
enum class ArtFormat : std::uint8_t
{
    jpeg,
    png,
    unsupported, // GIF8, RIFF....WEBP, <svg, or <?xml ... <svg
    text,        // HTML or other text: an error page
    unknown,
};
ArtFormat sniff_art(std::span<const std::uint8_t> bytes);

class ArtFetcher;
// One download into `bytes` (empty unless ok). A JPEG may be up to max_bytes, anything else up
// to kArtOtherCap (or max_bytes, if lower).
ImageFetch fetch_image(ArtFetcher &fetcher, const char *url, std::vector<std::uint8_t> *bytes,
                       std::size_t max_bytes = kArtJpegCap,
                       const iptv::http::RequestControl *control = nullptr);

// At most kHandles connections kept for reuse (keep-alive), lent one per download. With all
// lent, a download uses a connection of its own, closed after it. Thread-safe.
class ArtFetcher
{
  public:
    static constexpr std::size_t kHandles = 3;
    ArtFetcher() = default;
    ~ArtFetcher();
    ArtFetcher(const ArtFetcher &) = delete;
    ArtFetcher &operator=(const ArtFetcher &) = delete;
    // Closes the idle connections (the next download opens one).
    void close_idle();
    // Suspended: a connection handed back is closed, not kept. Suspending closes the idle ones.
    void set_suspended(bool suspended);

  private:
    friend ImageFetch fetch_image(ArtFetcher &, const char *, std::vector<std::uint8_t> *,
                                  std::size_t, const iptv::http::RequestControl *);
    platform::ArtConnection *borrow();
    void give_back(platform::ArtConnection *connection);
    std::mutex mutex_;
    std::vector<platform::ArtConnection *> idle_;
    std::size_t lent_ = 0;
    bool suspended_ = false;
};

// A download of `url`, rewritten to `fetch_url` for its role. When the rewrite is a different
// address and answers 404 or 410, the original is tried once. skip_rewrite: the rewrite is
// known to be missing, so only the original is tried. The attempts are in order; the bytes are
// the last one's.
struct ArtAttempt
{
    std::string url;
    ImageFetch fetch;
};
std::vector<ArtAttempt> fetch_art(ArtFetcher &fetcher, const std::string &url,
                                  const std::string &fetch_url, bool skip_rewrite,
                                  std::vector<std::uint8_t> *bytes,
                                  std::size_t max_bytes = kArtJpegCap,
                                  const iptv::http::RequestControl *control = nullptr);

// Addresses that failed, and until when (unix seconds), at most kCapacity, least recently used
// first out. transient: 1 min, then 10 min if the server answered (an outage stays at 1 min),
// cleared when the network returns; refused: 10 min;
// not_found, unsupported and too_large: 24 h; decode_failed: 1 h, then 24 h. An expired entry
// is kept for the next, longer wait until it succeeds. Not thread-safe.
class NegativeCache
{
  public:
    static constexpr std::size_t kCapacity = 4096;
    struct Entry
    {
        FetchClass cls = FetchClass::transient;
        std::uint64_t until = 0;
        std::uint64_t source = 0; // the source's fingerprint; 0 for none
        unsigned failures = 0;
    };
    // Kept on disk (3n); the others live in memory only.
    static bool persists(FetchClass cls);
    // ok and cancelled record nothing.
    void record(std::string_view url, FetchClass cls, std::uint64_t now, std::uint64_t source = 0,
                bool answered = true);
    void record(std::string_view url, const ImageFetch &fetch, std::uint64_t now,
                std::uint64_t source = 0)
    {
        record(url, fetch.cls, now, source, fetch.answered);
    }
    // A failure read back from the disk: blocks until `until`, as it was.
    void remember(std::string_view url, FetchClass cls, std::uint64_t until, unsigned failures,
                  std::uint64_t source = 0);
    // The class that still blocks `url` at `now`.
    std::optional<FetchClass> blocked(std::string_view url, std::uint64_t now);
    const Entry *find(std::string_view url) const;
    void forget(std::string_view url);
    void network_returned();
    void clear_source(std::uint64_t source);
    std::size_t size() const
    {
        return entries_.size();
    }

  private:
    using Order = std::list<std::string>;
    struct Slot
    {
        Entry entry;
        Order::iterator at;
    };
    void erase(std::unordered_map<std::string, Slot>::iterator found);
    Order order_; // most recent first
    std::unordered_map<std::string, Slot> entries_;
};
} // namespace ptv
