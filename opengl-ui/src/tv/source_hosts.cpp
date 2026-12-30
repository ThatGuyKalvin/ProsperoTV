// ProsperoTV - Server address failover and health for sources with several addresses.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/source_hosts.hpp"
#include "iptv_origin.h"
#include "iptv_xtream.h"
#include "tv/diag.hpp"
#include "tv/persisted_keys.hpp"
#include "tv/platform.hpp"
#include <algorithm>
#include <cstdio>

namespace ptv
{
namespace
{
constexpr std::int64_t kLastOkWriteSeconds = 15 * 60;
constexpr std::uint64_t kSayAgainSeconds = 60 * 60;

std::uint64_t backoff_seconds(unsigned step)
{
    constexpr auto count = sizeof(kProbeBackoffMinutes) / sizeof(kProbeBackoffMinutes[0]);
    return std::uint64_t(kProbeBackoffMinutes[std::min<std::size_t>(step, count - 1)]) * 60u;
}

std::string_view first_text(std::string_view body)
{
    if (body.starts_with("\xEF\xBB\xBF"))
        body.remove_prefix(3);
    const auto at = body.find_first_not_of(" \t\r\n");
    return at == std::string_view::npos ? std::string_view{} : body.substr(at);
}
} // namespace

Endpoint endpoint_of(std::string_view url)
{
    const auto query = url.find('?');
    const auto path = url.substr(0, query);
    if (!path.ends_with("/player_api.php"))
        return Endpoint::other;
    return query != std::string_view::npos &&
                   (url.find("&action=", query) != std::string_view::npos ||
                    url.find("?action=", query) != std::string_view::npos)
               ? Endpoint::list
               : Endpoint::signin;
}

bool signin_shape(std::string_view body)
{
    iptv::XtreamAuth auth;
    const auto status = iptv::ParseXtreamAuth(body, &auth);
    return status != iptv::XtreamStatus::malformed_json && status != iptv::XtreamStatus::too_large;
}

bool list_shape(std::string_view body)
{
    const auto text = first_text(body);
    return !text.empty() && (text.front() == '[' || text.front() == '{');
}

Verdict classify(const iptv::http::FetchResult &result, Endpoint endpoint, bool body_started,
                 bool shape_ok)
{
    using iptv::http::Status;
    // The server answered; only the gzip it was asked for failed (fetch_list_via_hosts). Relies on
    // -10061 and -10100 coming only from requests that asked for gzip.
    if (iptv::http::GzipFailed(result))
        return Verdict::answered;
    switch (result.status)
    {
    case Status::ok:
    case Status::stopped:
        return shape_ok ? Verdict::answered : Verdict::next;
    case Status::cancelled:
        return Verdict::cancelled;
    case Status::request_failed:
        if (result.native_error == -10042)
            return Verdict::cancelled;
        if (result.native_error == -10001 || result.native_error == -10003)
            return Verdict::stop;
        return body_started ? Verdict::broke : Verdict::next;
    case Status::deadline_exceeded:
    case Status::read_failed:
        return body_started ? Verdict::broke : Verdict::next;
    case Status::redirect_error:
        return Verdict::next;
    case Status::http_status_error:
        if (result.http_status >= 500 && result.http_status <= 599)
            return Verdict::next;
        // A dead panel's web server: no player_api.php there.
        if (endpoint != Endpoint::other && (result.http_status == 404 || result.http_status == 405))
            return Verdict::next;
        return Verdict::answered;
    case Status::response_too_large:
        return Verdict::answered;
    default:
        return Verdict::stop;
    }
}

bool offline_failure(const iptv::http::FetchResult &result)
{
    // -1 is the host stand-in's unreachable network.
    return result.status == iptv::http::Status::request_failed &&
           (result.native_error == -10006 || result.native_error == -10007 ||
            result.native_error == -1);
}

std::string failure_text(const iptv::http::FetchResult &result, bool shape_ok)
{
    using iptv::http::Status;
    switch (result.status)
    {
    case Status::ok:
    case Status::stopped:
        if (!shape_ok)
            return std::string(result.bytes == 0 ? saved::kEmptyAnswer : saved::kNotAServer);
        return {};
    case Status::request_failed:
        switch (result.native_error)
        {
        case -10006:
            return std::string(saved::kNameNotFound);
        case -10007:
        case -1:
            return std::string(saved::kConnectionRefused);
        case -10028:
            return std::string(saved::kTimedOut);
        case -10035:
        case -10060:
            return std::string(saved::kSecureFailed);
        default:
            return saved::kConnectionFailed.with(result.native_error);
        }
    case Status::deadline_exceeded:
        return std::string(saved::kTimedOut);
    case Status::read_failed:
        return std::string(saved::kDropped);
    case Status::redirect_error:
        return std::string(saved::kRedirectLoop);
    case Status::http_status_error:
        return (result.http_status >= 500                                ? saved::kServerError
                : result.http_status == 404 || result.http_status == 405 ? saved::kNotFound
                                                                         : saved::kRefused)
            .with(result.http_status);
    default:
        return saved::kFailed.with(static_cast<int>(result.status));
    }
}

// ---- HostRoutes ----
// Says each error of an address once, with the number the screen leaves out. Declared before the
// lock, so the app log is written once the lock is gone.
class HostRoutes::ErrorLog
{
  public:
    ~ErrorLog()
    {
        if (!text_.empty())
            diag::log("[hosts] an address failed: %s", text_.c_str());
    }
    // No error is a success: the same errors may be said again, but not from an address that
    // keeps coming and going.
    void note(Entry &entry, const std::string &error, std::uint64_t now)
    {
        auto &said = entry.logged;
        if (error.empty())
        {
            if (now >= entry.logged_at + kSayAgainSeconds)
                said.clear();
        }
        else if (std::find(said.begin(), said.end(), error) == said.end())
        {
            said.push_back(error);
            entry.logged_at = now;
            text_ = error;
        }
    }

  private:
    std::string text_;
};

bool HostRoutes::live(const Entry &entry)
{
    return entry.host.enabled && (entry.host.flags & kHostRemoved) == 0;
}

HostRoutes::Entry *HostRoutes::find(Row &row, std::string_view url)
{
    for (auto &entry : row.entries)
        if (entry.host.url == url)
            return &entry;
    return nullptr;
}

void HostRoutes::configure(std::int64_t id, const std::vector<SourceHost> &hosts)
{
    const std::lock_guard lock(mutex_);
    Row next;
    const auto old = rows_.find(id);
    std::string active;
    if (old != rows_.end() && old->second.active < old->second.entries.size())
        active = old->second.entries[old->second.active].host.url;
    for (const auto &host : hosts)
    {
        Entry entry{host, host.last_ok};
        if (old != rows_.end())
            if (const auto *kept = find(old->second, host.url))
            {
                entry = *kept;
                entry.host.enabled = host.enabled;
                entry.host.flags = host.flags;
            }
        if (entry.host.health == HostHealth::unhealthy && entry.probe_after == 0)
            entry.probe_after =
                static_cast<std::uint64_t>(std::max<std::int64_t>(entry.host.last_fail, 0)) +
                backoff_seconds(0);
        next.entries.push_back(std::move(entry));
    }
    if (std::none_of(next.entries.begin(), next.entries.end(), live))
    {
        rows_.erase(id);
        return;
    }
    next.active = next.entries.size();
    for (std::size_t i = 0; i < next.entries.size(); ++i)
        if (live(next.entries[i]) && next.entries[i].host.url == active)
            next.active = i;
    for (int pass = 0; pass < 2 && next.active == next.entries.size(); ++pass)
        for (std::size_t i = 0; i < next.entries.size() && next.active == next.entries.size(); ++i)
            if (live(next.entries[i]) &&
                (pass == 1 || next.entries[i].host.health != HostHealth::unhealthy))
                next.active = i;
    if (old != rows_.end())
    {
        next.progress = old->second.progress;
        for (const auto &url : old->second.checks)
            if (const auto *entry = find(next, url); entry && live(*entry))
                next.checks.push_back(url);
    }
    rows_[id] = std::move(next);
}

void HostRoutes::keep_only(const std::vector<std::int64_t> &ids)
{
    const std::lock_guard lock(mutex_);
    std::erase_if(rows_, [&](const auto &row)
                  { return std::find(ids.begin(), ids.end(), row.first) == ids.end(); });
}

bool HostRoutes::routed(std::int64_t id) const
{
    const std::lock_guard lock(mutex_);
    return rows_.contains(id);
}

std::vector<std::string> HostRoutes::order(std::int64_t id) const
{
    const std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    const auto row = rows_.find(id);
    if (row == rows_.end())
        return out;
    const auto &entries = row->second.entries;
    if (row->second.active < entries.size())
        out.push_back(entries[row->second.active].host.url);
    for (const bool unhealthy : {false, true})
        for (std::size_t i = 0; i < entries.size(); ++i)
            if (i != row->second.active && live(entries[i]) &&
                (entries[i].host.health == HostHealth::unhealthy) == unhealthy)
                out.push_back(entries[i].host.url);
    return out;
}

std::vector<std::string> HostRoutes::aliases(std::int64_t id) const
{
    const std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    if (const auto row = rows_.find(id); row != rows_.end())
        for (const auto &entry : row->second.entries)
            out.push_back(entry.host.url);
    return out;
}

std::string HostRoutes::active(std::int64_t id) const
{
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(id);
    return row != rows_.end() && row->second.active < row->second.entries.size()
               ? row->second.entries[row->second.active].host.url
               : std::string{};
}

std::vector<SourceHost> HostRoutes::hosts(std::int64_t id) const
{
    const std::lock_guard lock(mutex_);
    std::vector<SourceHost> out;
    if (const auto row = rows_.find(id); row != rows_.end())
        for (const auto &entry : row->second.entries)
            out.push_back(entry.host);
    return out;
}

void HostRoutes::report_ok(std::int64_t id, std::string_view url, std::uint64_t now,
                           bool make_active, std::string refused)
{
    ErrorLog log;
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(id);
    Entry *entry = row != rows_.end() ? find(row->second, url) : nullptr;
    if (!entry)
        return;
    auto &host = entry->host;
    log.note(*entry, refused, now);
    const bool changed =
        host.health != HostHealth::healthy || host.last_error != refused || host.failures != 0;
    host.health = HostHealth::healthy;
    host.last_error = std::move(refused);
    host.failures = 0;
    host.last_ok = static_cast<std::int64_t>(now);
    entry->probe_step = 0;
    entry->probe_after = 0;
    if (changed || host.last_ok - entry->stored_last_ok >= kLastOkWriteSeconds)
        entry->dirty = true;
    if (make_active && live(*entry))
        row->second.active = static_cast<std::size_t>(entry - row->second.entries.data());
}

void HostRoutes::fail(Row &, Entry &entry, std::uint64_t now, std::string error)
{
    auto &host = entry.host;
    if (host.health != HostHealth::unhealthy)
    {
        entry.probe_step = 0;
        entry.probe_after = now + backoff_seconds(0);
    }
    host.health = HostHealth::unhealthy;
    ++host.failures;
    host.last_fail = static_cast<std::int64_t>(now);
    host.last_error = std::move(error);
    entry.dirty = true;
}

void HostRoutes::report_fail(std::int64_t id, std::string_view url, std::uint64_t now,
                             std::string error)
{
    ErrorLog log;
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(id);
    Entry *entry = row != rows_.end() ? find(row->second, url) : nullptr;
    if (!entry)
        return;
    log.note(*entry, error, now);
    fail(row->second, *entry, now, std::move(error));
}

void HostRoutes::report_broke(std::int64_t id, std::string_view url, std::uint64_t now,
                              std::string error)
{
    ErrorLog log;
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(id);
    Entry *entry = row != rows_.end() ? find(row->second, url) : nullptr;
    if (!entry)
        return;
    log.note(*entry, error, now);
    auto &entries = row->second.entries;
    const auto index = static_cast<std::size_t>(entry - entries.data());
    std::size_t other = entries.size();
    for (int pass = 0; pass < 2 && other == entries.size(); ++pass)
        for (std::size_t i = 0; i < entries.size() && other == entries.size(); ++i)
            if (i != index && live(entries[i]) &&
                (pass == 1 || entries[i].host.health != HostHealth::unhealthy))
                other = i;
    if (other == entries.size())
    {
        // The only address: nothing to demote it below.
        ++entry->host.failures;
        entry->host.last_fail = static_cast<std::int64_t>(now);
        entry->host.last_error = std::move(error);
        entry->dirty = true;
        return;
    }
    fail(row->second, *entry, now, std::move(error));
    if (row->second.active == index)
        row->second.active = other;
}

std::vector<std::pair<std::int64_t, SourceHost>> HostRoutes::take_dirty()
{
    const std::lock_guard lock(mutex_);
    std::vector<std::pair<std::int64_t, SourceHost>> out;
    for (auto &[id, row] : rows_)
        for (auto &entry : row.entries)
            if (entry.dirty)
            {
                entry.dirty = false;
                entry.stored_last_ok = entry.host.last_ok;
                out.emplace_back(id, entry.host);
            }
    return out;
}

bool HostRoutes::has_dirty() const
{
    const std::lock_guard lock(mutex_);
    for (const auto &[id, row] : rows_)
        for (const auto &entry : row.entries)
            if (entry.dirty)
                return true;
    return false;
}

std::optional<HostRoutes::Probe> HostRoutes::next_probe(std::uint64_t now)
{
    const std::lock_guard lock(mutex_);
    for (auto &[id, row] : rows_)
        if (row.progress.running)
            return std::nullopt;
    for (auto &[id, row] : rows_)
        if (!row.checks.empty())
        {
            Probe probe{id, row.checks.front(), true};
            row.checks.erase(row.checks.begin());
            row.progress.running = true;
            return probe;
        }
    for (auto &[id, row] : rows_)
        for (std::size_t i = 0; i < row.active && i < row.entries.size(); ++i)
            if (live(row.entries[i]) && row.entries[i].probe_after <= now)
                return Probe{id, row.entries[i].host.url, false};
    return std::nullopt;
}

bool HostRoutes::has_due_probe(std::uint64_t now) const
{
    const std::lock_guard lock(mutex_);
    for (const auto &[id, row] : rows_)
        if (row.progress.running)
            return false;
    for (const auto &[id, row] : rows_)
    {
        if (!row.checks.empty())
            return true;
        for (std::size_t i = 0; i < row.active && i < row.entries.size(); ++i)
            if (live(row.entries[i]) && row.entries[i].probe_after <= now)
                return true;
    }
    return false;
}

void HostRoutes::probe_finished(const Probe &probe, ProbeResult result, std::uint64_t now,
                                std::string error)
{
    ErrorLog log;
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(probe.row);
    if (row == rows_.end())
        return;
    if (probe.check)
    {
        auto &progress = row->second.progress;
        progress.running = false;
        if (result == ProbeResult::cancelled)
            row->second.checks.insert(row->second.checks.begin(), probe.url);
        else
            ++progress.done;
        if (row->second.checks.empty() && !progress.running)
            progress = {};
    }
    Entry *entry = find(row->second, probe.url);
    if (!entry)
        return;
    auto &host = entry->host;
    const auto index = static_cast<std::size_t>(entry - row->second.entries.data());
    const auto later = [&]
    {
        entry->probe_step = std::min<unsigned>(entry->probe_step + 1, 5);
        entry->probe_after = now + backoff_seconds(entry->probe_step);
    };
    if (result == ProbeResult::refused && error.empty())
        error = saved::kSignInRefused;
    if (result == ProbeResult::refused || result == ProbeResult::failed)
        log.note(*entry, error, now);
    else if (result == ProbeResult::ok)
        log.note(*entry, {}, now);
    switch (result)
    {
    case ProbeResult::ok:
    {
        const bool changed =
            host.health != HostHealth::healthy || !host.last_error.empty() || host.failures != 0;
        host.health = HostHealth::healthy;
        host.last_error.clear();
        host.failures = 0;
        host.last_ok = static_cast<std::int64_t>(now);
        entry->probe_step = 0;
        entry->probe_after = 0;
        if (changed || host.last_ok - entry->stored_last_ok >= kLastOkWriteSeconds)
            entry->dirty = true;
        // Back to an address ahead of the one in use; a backup that answers stays behind it.
        if (live(*entry) && index < row->second.active)
            row->second.active = index;
        break;
    }
    case ProbeResult::refused:
        host.last_error = std::move(error);
        entry->dirty = true;
        later();
        break;
    case ProbeResult::failed:
        if (host.health != HostHealth::unhealthy)
            fail(row->second, *entry, now, std::move(error));
        else
        {
            ++host.failures;
            host.last_fail = static_cast<std::int64_t>(now);
            host.last_error = std::move(error);
            entry->dirty = true;
            later();
        }
        break;
    case ProbeResult::offline:
        entry->probe_after = now + backoff_seconds(entry->probe_step);
        break;
    case ProbeResult::cancelled:
        break;
    }
}

bool HostRoutes::check(std::int64_t id, std::string_view url)
{
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(id);
    if (row == rows_.end())
        return false;
    auto &checks = row->second.checks;
    for (const auto &entry : row->second.entries)
        if (live(entry) && (url.empty() || entry.host.url == url) &&
            std::find(checks.begin(), checks.end(), entry.host.url) == checks.end())
        {
            checks.push_back(entry.host.url);
            ++row->second.progress.total;
        }
    return true;
}

HostRoutes::CheckProgress HostRoutes::check_progress(std::int64_t id) const
{
    const std::lock_guard lock(mutex_);
    const auto row = rows_.find(id);
    return row != rows_.end() ? row->second.progress : CheckProgress{};
}

HostRoutes::GzipState HostRoutes::gzip_state(std::string_view origin) const
{
    const std::lock_guard lock(mutex_);
    const auto found = gzip_.find(origin);
    return found == gzip_.end() ? GzipState::unknown
           : found->second      ? GzipState::shown
                                : GzipState::refused;
}

void HostRoutes::note_gzip(std::string_view origin, bool works)
{
    const std::lock_guard lock(mutex_);
    const auto found = gzip_.find(origin);
    if (found == gzip_.end())
        gzip_.emplace(origin, works);
    else if (found->second) // a refusal stays for the session
        found->second = works;
}

// ---- the walk ----

namespace
{
bool asks_gzip(const HostRoutes *routes, AskGzip gzip, const std::string &origin)
{
    if (!routes || origin.empty())
        return false;
    const auto state = routes->gzip_state(origin);
    return gzip == AskGzip::sign_in
               ? state != HostRoutes::GzipState::refused
               : gzip == AskGzip::if_shown && state == HostRoutes::GzipState::shown;
}

// Bounds moving between addresses only: once a reply has begun it may take as long as it needs.
struct Deadline
{
    const iptv::http::RequestControl *outer = nullptr;
    std::uint64_t end = 0;
    bool expired = false, started = false;
    const char *buffer = nullptr; // a whole-reply download: its first byte shows the reply began
    bool outer_cancelled() const
    {
        return outer && outer->cancelled && outer->cancelled(outer->context);
    }
    static bool cancelled(void *self)
    {
        auto *deadline = static_cast<Deadline *>(self);
        if (deadline->outer_cancelled())
            return true;
        if (!deadline->started && deadline->buffer && deadline->buffer[0] != '\0')
            deadline->started = true;
        if (!deadline->started && platform::monotonic_us() >= deadline->end)
            deadline->expired = true;
        return deadline->expired;
    }
};

struct Attempt
{
    iptv::http::FetchResult result;
    bool body_started = false, shape_ok = true, empty = false;
};

template <typename Send>
iptv::http::FetchResult walk(HostRoutes *routes, std::int64_t row, const std::string &url,
                             const iptv::http::RequestControl *control,
                             const iptv::http::RequestHeaders *headers, Send send)
{
    std::string base;
    std::vector<std::string> order;
    if (routes && row != 0)
        for (const auto &alias : routes->aliases(row))
            if (iptv::UrlOnBase(url, alias) != std::string::npos)
            {
                base = alias;
                order = routes->order(row);
                break;
            }
    if (base.empty() || order.empty())
    {
        Deadline unused;
        return send(url, headers, control, unused).result;
    }
    const auto endpoint = endpoint_of(url);
    Deadline deadline{control, platform::monotonic_us() + kWalkMicros};
    const iptv::http::RequestControl limited{&Deadline::cancelled, &deadline,
                                             control ? control->owner : nullptr};
    struct Failed
    {
        std::string host, error;
        bool offline = false, empty = false;
    };
    std::vector<Failed> failed;
    iptv::http::FetchResult last{};
    for (std::size_t i = 0; i < order.size(); ++i)
    {
        std::string target, origin;
        if (!iptv::RebaseUrl(url, base, order[i], &target))
            continue;
        iptv::http::RequestHeaders moved{};
        if (headers)
        {
            moved = *headers;
            if (moved.credential_origin &&
                iptv::RebaseUrl(moved.credential_origin, base, order[i], &origin))
                moved.credential_origin = origin.c_str();
        }
        deadline.started = false;
        const auto attempt = send(target, headers ? &moved : nullptr, &limited, deadline);
        last = attempt.result;
        const auto verdict = classify(last, endpoint, attempt.body_started, attempt.shape_ok);
        if (verdict == Verdict::cancelled && deadline.expired && !deadline.outer_cancelled())
        {
            last.status = iptv::http::Status::deadline_exceeded;
            diag::event("server addresses: gave up after %u s at address %zu of %zu",
                        static_cast<unsigned>(kWalkMicros / 1000000u), i + 1, order.size());
            break;
        }
        if (verdict == Verdict::cancelled || verdict == Verdict::stop)
            return last;
        if (verdict == Verdict::next)
        {
            failed.push_back({order[i], failure_text(last, attempt.shape_ok),
                              offline_failure(last),
                              attempt.empty && last.status == iptv::http::Status::ok});
            diag::event("server addresses: address %zu of %zu did not answer (%s)", i + 1,
                        order.size(), failed.back().error.c_str());
            continue;
        }
        const auto now = platform::unix_time();
        for (auto &miss : failed)
            routes->report_fail(row, miss.host, now, std::move(miss.error));
        if (verdict == Verdict::answered)
            routes->report_ok(row, order[i], now, true,
                              last.status == iptv::http::Status::http_status_error
                                  ? failure_text(last)
                                  : std::string{});
        else
            routes->report_broke(row, order[i], now, failure_text(last));
        if (!failed.empty())
            diag::event("server addresses: answered by address %zu of %zu", i + 1, order.size());
        return last;
    }
    // All unreachable (offline) or all the same empty answer (the account): no address is to blame.
    const auto all = [&](bool Failed::*field)
    {
        return !failed.empty() && std::all_of(failed.begin(), failed.end(),
                                              [&](const Failed &miss) { return miss.*field; });
    };
    if (!all(&Failed::offline) && !all(&Failed::empty))
    {
        const auto now = platform::unix_time();
        for (auto &miss : failed)
            routes->report_fail(row, miss.host, now, std::move(miss.error));
    }
    return last;
}

// Holds back a list whose first character is not JSON, so another address can be asked.
struct ShapeGate
{
    const iptv::http::ListSink *sink = nullptr;
    Endpoint endpoint = Endpoint::other;
    bool *received = nullptr;
    bool decided = false, bad = false, started = false;
    static bool write(void *self, const char *data, std::size_t bytes)
    {
        auto &gate = *static_cast<ShapeGate *>(self);
        if (bytes != 0)
            *gate.received = true;
        if (gate.endpoint == Endpoint::other)
            gate.started = gate.started || bytes != 0;
        else if (!gate.decided)
        {
            const std::string_view piece(data, bytes);
            const auto at = piece.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
            if (at != std::string_view::npos)
            {
                gate.decided = true;
                gate.bad = piece[at] != '[' && piece[at] != '{';
                if (gate.bad)
                    return false;
                gate.started = true;
            }
        }
        return gate.sink->write(gate.sink->context, data, bytes);
    }
};
} // namespace

iptv::http::FetchResult fetch_via_hosts(HostRoutes *routes, std::int64_t row,
                                        const std::string &url, char *buffer, std::size_t capacity,
                                        std::size_t max_bytes,
                                        const iptv::http::RequestControl *control,
                                        const iptv::http::RequestHeaders *headers, AskGzip gzip)
{
    const auto endpoint = endpoint_of(url);
    return walk(
        routes, row, url, control, headers,
        [&](const std::string &target, const iptv::http::RequestHeaders *moved,
            const iptv::http::RequestControl *limited, Deadline &deadline)
        {
            Attempt attempt;
            if (capacity != 0)
            {
                buffer[0] = '\0';
                deadline.buffer = buffer;
            }
            const auto origin = iptv::http::CanonicalOrigin(target.c_str());
            auto asked = moved ? *moved : iptv::http::RequestHeaders{};
            asked.accept_gzip = asks_gzip(routes, gzip, origin);
            const auto get = [&]
            {
                if (capacity != 0)
                    buffer[0] = '\0';
                attempt.result = platform::fetch(target.c_str(), buffer, capacity, max_bytes,
                                                 limited, asked.accept_gzip ? &asked : moved);
                // A whole reply in the buffer: a broken one is simply asked for again.
                const std::string_view body(buffer, std::min(attempt.result.bytes, capacity));
                attempt.shape_ok = endpoint == Endpoint::signin ? signin_shape(body)
                                   : endpoint == Endpoint::list ? list_shape(body)
                                                                : true;
                attempt.empty = endpoint == Endpoint::list && first_text(body).empty();
            };
            get();
            const bool ok = attempt.result.status == iptv::http::Status::ok;
            const bool in_gzip =
                attempt.result.content_encoding == iptv::http::ContentEncoding::gzip;
            // Not decodable, or decoded into no answer: this request again at once, plain.
            if (asked.accept_gzip &&
                (iptv::http::GzipFailed(attempt.result) || (ok && in_gzip && !attempt.shape_ok)))
            {
                const bool failed = !ok;
                asked.accept_gzip = false;
                get();
                // Plain for the session when gzip was the trouble.
                if (failed || attempt.shape_ok)
                {
                    routes->note_gzip(origin, false);
                    diag::event("[http] gzip origin=<redacted> shown=0 (asked again plain)");
                }
            }
            // Decoded and parsed (one that did not was asked again above).
            else if (gzip == AskGzip::sign_in && asked.accept_gzip && ok && in_gzip)
            {
                if (routes->gzip_state(origin) != HostRoutes::GzipState::shown)
                    diag::event("[http] gzip origin=<redacted> shown=1");
                routes->note_gzip(origin, true);
            }
            deadline.buffer = nullptr;
            return attempt;
        });
}

iptv::http::FetchResult
fetch_list_via_hosts(HostRoutes *routes, std::int64_t row, const std::string &url,
                     const iptv::http::ListSink &sink, std::size_t max_bytes,
                     const iptv::http::RequestControl *control,
                     const iptv::http::RequestHeaders *headers, AskGzip gzip)
{
    const auto endpoint = endpoint_of(url);
    return walk(routes, row, url, control, headers,
                [&](const std::string &target, const iptv::http::RequestHeaders *moved,
                    const iptv::http::RequestControl *limited, Deadline &deadline)
                {
                    ShapeGate gate;
                    Attempt attempt;
                    const auto origin = iptv::http::CanonicalOrigin(target.c_str());
                    auto asked = moved ? *moved : iptv::http::RequestHeaders{};
                    asked.accept_gzip = asks_gzip(routes, gzip, origin);
                    const auto get = [&]
                    {
                        gate = ShapeGate{&sink, endpoint, &deadline.started};
                        const iptv::http::ListSink gated{&ShapeGate::write, &gate};
                        attempt.result =
                            platform::fetch_list(target.c_str(), gated, max_bytes, limited,
                                                 asked.accept_gzip ? &asked : moved);
                    };
                    get();
                    if (asked.accept_gzip && iptv::http::GzipFailed(attempt.result))
                    {
                        routes->note_gzip(origin, false);
                        // Nothing taken yet: again at once, plain. Otherwise classify() blames
                        // no address and only later requests go plain.
                        const bool again = !deadline.started;
                        diag::event("[http] gzip origin=<redacted> shown=0 (a list%s)",
                                    again ? ", asked again plain" : "");
                        if (again)
                        {
                            asked.accept_gzip = false;
                            get();
                        }
                    }
                    attempt.body_started = gate.started;
                    attempt.shape_ok = !gate.bad && (endpoint == Endpoint::other || gate.decided);
                    attempt.empty = endpoint == Endpoint::list && !gate.decided;
                    return attempt;
                });
}

// ---- playback ----

bool rebase_to(const std::vector<std::string> &aliases, std::string_view active,
               std::string_view url, std::string *out)
{
    for (const auto &alias : aliases)
        if (iptv::RebaseUrl(url, alias, active, out))
            return true;
    return false;
}

Candidates expand_candidates(const std::vector<std::string> &aliases,
                             const std::vector<std::string> &order,
                             const std::vector<std::string> &urls,
                             const std::string &credential_origin)
{
    Candidates out;
    out.urls = urls;
    const auto on_alias = [&](std::string_view url) -> const std::string *
    {
        for (const auto &alias : aliases)
            if (iptv::UrlOnBase(url, alias) != std::string::npos)
                return &alias;
        return nullptr;
    };
    std::size_t panel = urls.size();
    const std::string *panel_base = nullptr;
    for (std::size_t i = 0; i < urls.size() && !panel_base; ++i)
        if ((panel_base = on_alias(urls[i])))
            panel = i;
    if (order.empty() || !panel_base)
        return out;
    // One address and the URL already on it: nothing to change.
    if (order.size() == 1 && iptv::UrlOnBase(urls[panel], order[0]) != std::string::npos)
        return out;
    std::vector<std::string> list;
    if (panel > 0)
        list.push_back(urls[0]);
    for (const auto &host : order)
    {
        std::string moved;
        if (iptv::RebaseUrl(urls[panel], *panel_base, host, &moved))
            list.push_back(std::move(moved));
    }
    for (std::size_t i = panel > 0 ? 1 : 0; i < urls.size(); ++i)
    {
        if (i == panel)
            continue;
        std::string moved;
        if (const auto *base = on_alias(urls[i]);
            base && iptv::RebaseUrl(urls[i], *base, order.front(), &moved))
            list.push_back(std::move(moved));
        else
            list.push_back(urls[i]);
    }
    out.urls.clear();
    for (auto &url : list)
        if (out.urls.size() < 6 &&
            std::find(out.urls.begin(), out.urls.end(), url) == out.urls.end())
            out.urls.push_back(std::move(url));
    // Credentials follow the address each candidate is on.
    const bool origin_on_alias = !credential_origin.empty() && on_alias(credential_origin);
    for (const auto &url : out.urls)
    {
        std::string origin;
        if (origin_on_alias)
            for (const auto &host : order)
                if (iptv::UrlOnBase(url, host) != std::string::npos)
                {
                    (void)rebase_to(aliases, host, credential_origin, &origin);
                    break;
                }
        out.origins.push_back(std::move(origin));
    }
    out.bases = order;
    return out;
}
} // namespace ptv
