// ProsperoTV - Server address failover and health for sources with several addresses.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_http.h"
#include "tv/source_record.hpp"
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ptv
{
// What a request asks of an Xtream server; only sign-in and list replies have a known shape.
enum class Endpoint
{
    signin,
    list,
    other
};
Endpoint endpoint_of(std::string_view url);
// next: try another address; broke: failed mid-body; stop: no address would do better.
enum class Verdict
{
    answered,
    next,
    broke,
    cancelled,
    stop
};
Verdict classify(const iptv::http::FetchResult &result, Endpoint endpoint, bool body_started,
                 bool shape_ok);
// A sign-in reply with a user_info object (auth=0 included); a list that starts like JSON.
bool signin_shape(std::string_view body);
bool list_shape(std::string_view body);
// DNS or connect failure: every address failing so means the console is offline.
bool offline_failure(const iptv::http::FetchResult &result);
// A short reason for the address sheet and the log.
std::string failure_text(const iptv::http::FetchResult &result, bool shape_ok = true);
// Back-off between probes of an address ahead of the one in use, in minutes.
inline constexpr unsigned kProbeBackoffMinutes[] = {2, 4, 8, 15, 30, 60};
// The background probe waits for any other download, a recording and any stream or share.
inline bool probe_held(bool downloads, bool recording, bool streaming)
{
    return downloads || recording || streaming;
}
// Which requests ask for gzip: a refresh's sign-in finds out; the big lists ask once it showed.
enum class AskGzip
{
    never,
    sign_in,
    if_shown
};
// The most one request spends walking addresses.
inline constexpr std::uint64_t kWalkMicros = 45u * 1000u * 1000u;

// Live health of every Xtream source's addresses; shared by the frame loop and the workers.
class HostRoutes
{
  public:
    struct Probe
    {
        std::int64_t row = 0;
        std::string url;
        bool check = false; // asked for by "Check now"
    };
    enum class ProbeResult
    {
        ok,
        refused, // the sign-in answered auth=0 or 4xx
        failed,
        offline, // every enabled address unreachable: no mark, same wait
        cancelled
    };
    struct CheckProgress
    {
        unsigned total = 0, done = 0;
        bool running = false;
    };
    // Replaces a row's addresses; keeps live state of addresses it already had.
    void configure(std::int64_t row, const std::vector<SourceHost> &hosts);
    void keep_only(const std::vector<std::int64_t> &rows);
    // A resting row (an Off source) gets no probe, asked for or due; its queued checks go, its
    // health is kept.
    void set_resting(std::int64_t row, bool resting);
    bool resting(std::int64_t row) const;
    bool routed(std::int64_t row) const;
    // Enabled addresses to try: the active one, then healthy and unknown, then unhealthy.
    std::vector<std::string> order(std::int64_t row) const;
    // Every stored address of the row (off and removed ones too): what stored URLs may name.
    std::vector<std::string> aliases(std::int64_t row) const;
    std::string active(std::int64_t row) const;
    // The row's addresses in list order with live health.
    std::vector<SourceHost> hosts(std::int64_t row) const;
    void report_ok(std::int64_t row, std::string_view url, std::uint64_t now, bool make_active,
                   std::string refused = {});
    void report_fail(std::int64_t row, std::string_view url, std::uint64_t now, std::string error);
    // Failed after its reply began: demoted for later requests, not retried.
    void report_broke(std::int64_t row, std::string_view url, std::uint64_t now, std::string error);
    // Changed addresses since the last call, for the library.
    std::vector<std::pair<std::int64_t, SourceHost>> take_dirty();
    bool has_dirty() const;
    // The next probe due: a "Check now" address, or an address ahead of the active one.
    std::optional<Probe> next_probe(std::uint64_t now);
    // next_probe() would give one; nothing is taken.
    bool has_due_probe(std::uint64_t now) const;
    void probe_finished(const Probe &probe, ProbeResult result, std::uint64_t now,
                        std::string error);
    // Queues a probe of every enabled address of the row, or of the one named.
    bool check(std::int64_t row, std::string_view url = {});
    CheckProgress check_progress(std::int64_t row) const;
    // Per server origin (iptv::http::CanonicalOrigin), for the session: a sign-in answered in
    // gzip that parsed, or gzip that failed where plain did not (never asked again).
    enum class GzipState
    {
        unknown,
        shown,
        refused
    };
    GzipState gzip_state(std::string_view origin) const;
    void note_gzip(std::string_view origin, bool works);

  private:
    struct Entry
    {
        SourceHost host;
        std::int64_t stored_last_ok = 0;
        std::uint64_t probe_after = 0;
        unsigned probe_step = 0;
        bool dirty = false;
    };
    struct Row
    {
        std::vector<Entry> entries;
        std::size_t active = 0;
        std::vector<std::string> checks;
        CheckProgress progress;
        bool resting = false;
    };
    static bool live(const Entry &entry);
    static Entry *find(Row &row, std::string_view url);
    void fail(Row &row, Entry &entry, std::uint64_t now, std::string error);
    mutable std::mutex mutex_;
    std::map<std::int64_t, Row> rows_;
    std::map<std::string, bool, std::less<>> gzip_;
};

// One request over a source's addresses in turn; row 0 or a URL on none goes straight through.
iptv::http::FetchResult fetch_via_hosts(HostRoutes *routes, std::int64_t row,
                                        const std::string &url, char *buffer, std::size_t capacity,
                                        std::size_t max_bytes,
                                        const iptv::http::RequestControl *control,
                                        const iptv::http::RequestHeaders *headers,
                                        AskGzip gzip = AskGzip::never);
iptv::http::FetchResult
fetch_list_via_hosts(HostRoutes *routes, std::int64_t row, const std::string &url,
                     const iptv::http::ListSink &sink, std::size_t max_bytes,
                     const iptv::http::RequestControl *control,
                     const iptv::http::RequestHeaders *headers, AskGzip gzip = AskGzip::never);

// Candidates: a CDN first, the panel URL on each address, alternates on the active; at most 6.
struct Candidates
{
    std::vector<std::string> urls;
    std::vector<std::string> origins; // per URL; empty keeps the request's own
    std::vector<std::string> bases;   // the addresses in order, for the player's reconnect
};
Candidates expand_candidates(const std::vector<std::string> &aliases,
                             const std::vector<std::string> &order,
                             const std::vector<std::string> &urls,
                             const std::string &credential_origin);
// Moves a stored URL (or origin) onto the active address; false when it is on none.
bool rebase_to(const std::vector<std::string> &aliases, std::string_view active,
               std::string_view url, std::string *out);
} // namespace ptv
