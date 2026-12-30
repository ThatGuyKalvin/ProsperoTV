// ProsperoTV - Source selection and personal browsing lists.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/usb_playlist.hpp"
#include "tv/backup.hpp"
#include "tv/category_path.hpp"
#include "tv/platform.hpp"
#include "tv/settings.hpp"
#include "tv/local_tv.hpp"
#include "tv/diag.hpp"
#include "tv/source_identity.hpp"
#include "iptv_origin.h"
#include "iptv_xtream.h"
#include "iptv_ime.h"

#include <algorithm>
#include <dirent.h>
#include <sys/stat.h>
#include <cstdio>

namespace ptv
{
namespace
{
SavedSource original_source(std::int64_t id)
{
    constexpr const char *names[] = {"No source", "Custom playlist", "Xtream Codes account",
                                     "MAC-code portal"};
    SavedSource source;
    source.id = id;
    source.kind = static_cast<int>(id - 1);
    source.name = names[id - 1];
    return source;
}
} // namespace

bool Model::export_shared_library(SharedLibrary &out)
{
    out = {};
    if (!require_parent() || !library_.ready())
        return false;
    for (const auto &source : library_.sources())
    {
        if (source.kind == 1 && usb_playlist_path(source.url))
            ++out.skipped_local;
        else if (portable_source(source))
            out.sources.push_back({source, library_.guide_url(source.id),
                                   library_.guide_mapping(source.id),
                                   !source_prefs(source.id).enabled});
    }
    out.favorites = user_.favorite_ids;
    for (const auto &folder : library_.folders())
    {
        const auto ids = library_.folder_channels(folder);
        out.folders[folder] = {ids.begin(), ids.end()};
    }
    std::string checked;
    return encode_shared_library(out, checked);
}
void Model::load_library()
{
    selected_source_id_ = static_cast<int>(active_source_) + 1;
    const auto settings = load_settings(data_dir_);
    hide_failed_ = settings.hide_failed;
    observed_set_ = observed_order_ = 0; // the file is read afresh
    category_source_ = 0;
    clear_usb_waits();
    if (!library_.open(path("prosperotv-library.sqlite3")))
    {
        notify(Level::warning, NoticeCode::library_unreadable);
        return;
    }
    reload_sources();
    // Import without altering any original credentials or catalog files.
    SavedSource originals[] = {original_source(1), original_source(2), original_source(3),
                               original_source(4)};
    originals[1].url = custom_url_;
    originals[2].url = xtream_.server_url;
    originals[2].username = xtream_.username;
    originals[2].password = xtream_.password;
    for (auto &source : originals)
        if (saved_source(source.id) == nullptr && !library_.save_source(&source))
            notify(Level::warning, NoticeCode::import_failed);
    // An earlier version kept the third-party list's address in the first slot.
    if (const auto *first = saved_source(1);
        first != nullptr && first->kind == 0 && !first->url.empty())
    {
        SavedSource none = originals[0];
        (void)library_.save_source(&none);
    }
    reload_sources();
    const auto saved = library_.selected_source();
    if (saved != 0 && saved_source(saved) != nullptr && saved_source(saved)->kind <= 5)
        selected_source_id_ = saved;
    // A last channel from a source that is Off is ignored; the saved choice stands.
    const auto last = library_.last_channel();
    if (const auto *previous = saved_source(last.first);
        settings.resume_last && previous != nullptr && previous->kind <= 5 &&
        !previous->url.empty() && source_prefs(last.first).enabled)
        selected_source_id_ = last.first;
    // With no source chosen, or the third-party list an earlier version chose, the first source
    // set up is used instead, in the user's order. A chosen source that is Off gives way to one
    // that is on; when none is, the chosen one is turned back on (an older build chose it), so
    // the source in use never reads Off. With no source chosen and all Off, none is used.
    if (const auto *chosen = saved_source(selected_source_id_);
        chosen == nullptr || chosen->kind == 0 || !source_prefs(chosen->id).enabled)
    {
        const bool off = chosen != nullptr && chosen->kind != 0;
        bool found = false;
        for (const auto &source : sources_)
            if (source.kind >= 1 && source.kind <= 5 && !source.url.empty() &&
                source_prefs(source.id).enabled)
            {
                selected_source_id_ = source.id;
                found = true;
                break;
            }
        if (off && !found)
        {
            const bool on = library_.set_source_enabled(selected_source_id_, true);
            diag::event("source in use was off and no other is on: turned on=%d", on ? 1 : 0);
            reload_sources();
        }
    }
    if (const auto *source = saved_source(selected_source_id_))
        select_source_record(*source);
    else
        selected_source_id_ = 1;
    warn_account_expiry();
}

// The library's rows, and their addresses in the failover table.
void Model::reload_sources()
{
    // An error keeps the rows read before.
    (void)library_.read_sources(&sources_);
    (void)library_.read_source_prefs(&prefs_);
    std::erase_if(list_unix_, [&](const auto &row) { return saved_source(row.first) == nullptr; });
    sync_routes();
}

// The rows never refreshed in this build, whose time is their saved list's file's. Read with a
// source's list; a refresh records its own time.
ListFiles Model::list_files() const
{
    ListFiles files;
    for (const auto &source : sources_)
        if (source.kind >= 1 && source.kind <= 5 && !source.url.empty() &&
            !source_prefs(source.id).ok_unix)
            files.emplace_back(
                source.id,
                SourcePaths::of(cache_dir_, source.id, static_cast<iptv::SourceKind>(source.kind))
                    .catalog);
    return files;
}

bool Model::all_sources_off() const
{
    if (const auto *in_use = saved_source(selected_source_id_);
        in_use != nullptr && in_use->kind >= 1 && in_use->kind <= 5 && !in_use->url.empty() &&
        source_prefs(in_use->id).enabled)
        return false;
    bool any = false;
    for (const auto &source : sources_)
        if (source.kind >= 1 && source.kind <= 5 && !source.url.empty())
        {
            if (source_prefs(source.id).enabled)
                return false;
            any = true;
        }
    return any;
}

std::optional<ModelStatus> Model::last_failure() const
{
    switch (source_prefs(selected_source_id_).outcome)
    {
    case SourceOutcome::failed:
        return ModelStatus::last_refresh_failed;
    case SourceOutcome::sign_in:
        return ModelStatus::last_sign_in_failed;
    case SourceOutcome::offline:
        return ModelStatus::last_refresh_offline;
    case SourceOutcome::none:
    case SourceOutcome::ok:
        break;
    }
    return std::nullopt;
}

SourcePrefs Model::source_prefs(std::int64_t id) const
{
    for (const auto &prefs : prefs_)
        if (prefs.source == id)
            return prefs;
    SourcePrefs prefs;
    prefs.source = id;
    prefs.position = id;
    return prefs;
}

std::int64_t Model::source_list_unix(std::int64_t id) const
{
    if (const auto ok = source_prefs(id).ok_unix)
        return ok;
    if (id == selected_source_id_ && catalog_loaded_ && saved_unix_)
        return static_cast<std::int64_t>(saved_unix_);
    const auto file = list_unix_.find(id);
    return file != list_unix_.end() ? file->second : 0;
}

bool Model::move_source(std::int64_t id, int step)
{
    if (step != -1 && step != 1)
        return false;
    // The rows Sources shows: not the empty first slot.
    std::vector<std::int64_t> order, shown;
    for (const auto &source : sources_)
    {
        order.push_back(source.id);
        if (source.kind >= 1 && source.kind <= 5)
            shown.push_back(source.id);
    }
    const auto at = std::find(shown.begin(), shown.end(), id);
    if (at == shown.end() || (step < 0 && at == shown.begin()) ||
        (step > 0 && at + 1 == shown.end()) || !require_parent())
        return false;
    const auto other = *(at + step);
    std::iter_swap(std::find(order.begin(), order.end(), id),
                   std::find(order.begin(), order.end(), other));
    if (!library_.set_source_order(order))
    {
        notify(Level::error, NoticeCode::source_not_saved);
        return false;
    }
    reload_sources();
    ++revision_;
    return true;
}

bool Model::set_source_enabled(std::int64_t id, bool enabled)
{
    const auto *source = saved_source(id);
    if (source == nullptr || id <= 1 || source->kind == 0 ||
        (!enabled && (id == selected_source_id_ || id == chosen_source_id())) || !require_parent())
        return false;
    if (!enabled && recording_from(id))
    {
        notify(Level::warning, NoticeCode::source_recording);
        return false;
    }
    if (!library_.set_source_enabled(id, enabled))
    {
        notify(Level::error, NoticeCode::source_not_saved);
        return false;
    }
    reload_sources(); // an Off row rests: its queued checks go
    if (!enabled && probe_ && probe_->taken && probe_->probe.row == id)
        stop_probe();
    ++revision_;
    return true;
}

bool Model::use_turning_on(std::int64_t id)
{
    // Not turned on for a choice that would be refused; set_source_enabled asks for the PIN.
    if (refresh_running())
    {
        notify(Level::warning, NoticeCode::update_running_choose);
        return false;
    }
    if (!source_prefs(id).enabled)
    {
        if (!set_source_enabled(id, true))
            return false;
        diag::event("source %lld turned on to be used", static_cast<long long>(id));
    }
    use_saved_source(id);
    return chosen_source_id() == id;
}

void Model::sync_routes()
{
    std::vector<std::int64_t> rows;
    for (const auto &source : sources_)
        if (source.kind == 2 && !source.hosts.empty())
        {
            routes_.configure(source.id, source.hosts);
            routes_.set_resting(source.id, !source_prefs(source.id).enabled); // no checks
            rows.push_back(source.id);
        }
    routes_.keep_only(rows);
    std::erase_if(server_hints_, [&](const auto &hint)
                  { return std::find(rows.begin(), rows.end(), hint.first) == rows.end(); });
}

std::vector<SourceHost> Model::source_hosts(std::int64_t id) const
{
    if (routes_.routed(id))
        return routes_.hosts(id);
    const auto *source = saved_source(id);
    return source ? source->hosts : std::vector<SourceHost>{};
}

bool Model::check_source_hosts(std::int64_t id, std::string_view url)
{
    // An Off source makes no network requests.
    if (!source_prefs(id).enabled)
    {
        notify(Level::warning, NoticeCode::source_off_no_check);
        return false;
    }
    return routes_.check(id, url);
}

std::string Model::suggested_host(std::int64_t id) const
{
    const auto hint = server_hints_.find(id);
    if (hint == server_hints_.end())
        return {};
    for (const auto &host : source_hosts(id))
        if (same_address(2, host.url, hint->second))
            return {};
    return hint->second;
}

namespace
{
constexpr std::size_t kMaxHosts = 16;

std::vector<SourceHost>::iterator find_host(std::vector<SourceHost> &hosts, std::string_view url)
{
    return std::find_if(hosts.begin(), hosts.end(),
                        [&](const SourceHost &host) { return host.url == url; });
}

std::size_t enabled_hosts(const std::vector<SourceHost> &hosts)
{
    return static_cast<std::size_t>(std::count_if(
        hosts.begin(), hosts.end(), [](const SourceHost &host) { return host.enabled; }));
}
} // namespace

bool Model::editable_hosts(std::int64_t id, std::vector<SourceHost> *live,
                           std::vector<SourceHost> *removed)
{
    const auto *source = saved_source(id);
    if (!source || source->kind != 2 || source->url.empty() || !require_parent())
        return false;
    live->clear();
    removed->clear();
    for (const auto &host : source_hosts(id))
        ((host.flags & kHostRemoved) ? removed : live)->push_back(host);
    return true;
}

bool Model::save_hosts(std::int64_t id, const std::vector<SourceHost> &hosts)
{
    if (!library_.save_hosts(id, hosts))
    {
        notify(Level::error, NoticeCode::addresses_not_saved);
        return false;
    }
    reload_sources();
    // The next refresh and the slot-3 file start from the new primary; nothing is reloaded.
    if (const auto *source = saved_source(id); source && source->kind == 2)
    {
        if (id == selected_source_id_)
            xtream_.server_url = source->url;
        if (id == 3)
            (void)iptv::SaveXtreamCredentials(path("prosperotv-xtream-v1.txt"),
                                              {source->url, source->username, source->password});
    }
    ++revision_;
    return true;
}

bool Model::add_source_host(std::int64_t id, std::string_view url)
{
    return replace_source_host(id, {}, url);
}

// An empty `url` adds `next` at the end; otherwise `next` takes that address's place.
bool Model::replace_source_host(std::int64_t id, std::string_view url, std::string_view next)
{
    std::vector<SourceHost> live, removed;
    if (!editable_hosts(id, &live, &removed))
        return false;
    std::string normalized;
    if (!iptv::NormalizeXtreamServerUrl(next, &normalized))
    {
        notify(Level::error, NoticeCode::server_unusable);
        return false;
    }
    const auto at = url.empty() ? live.end() : find_host(live, url);
    if (!url.empty() && at == live.end())
        return false;
    for (auto host = live.begin(); host != live.end(); ++host)
        if (host != at && same_address(2, host->url, normalized))
        {
            notify(Level::warning, NoticeCode::address_listed);
            return false;
        }
    if (at == live.end() && live.size() >= kMaxHosts)
    {
        notify(Level::warning, NoticeCode::addresses_full);
        return false;
    }
    // A removed copy of the new address gives way; the replaced one stays as a hidden alias.
    std::erase_if(removed, [&](const SourceHost &host)
                  { return same_address(2, host.url, normalized); });
    if (at == live.end())
    {
        SourceHost host;
        host.url = normalized;
        live.push_back(std::move(host));
    }
    else if (!same_address(2, at->url, normalized))
    {
        SourceHost old = *at;
        old.flags |= kHostRemoved;
        old.enabled = false;
        SourceHost host;
        host.url = normalized;
        host.enabled = at->enabled;
        host.flags = at->flags & kHostCredentialsChanged;
        *at = std::move(host);
        removed.push_back(std::move(old));
    }
    else
        return true;
    live.insert(live.end(), removed.begin(), removed.end());
    if (!save_hosts(id, live))
        return false;
    // Saved, but an Off source checks nothing until it is turned on.
    if (!source_prefs(id).enabled)
        notify(Level::ready, NoticeCode::address_saved_off);
    return true;
}

bool Model::move_source_host(std::int64_t id, std::string_view url, int step)
{
    std::vector<SourceHost> live, removed;
    if (!editable_hosts(id, &live, &removed))
        return false;
    const auto at = find_host(live, url);
    if (at == live.end())
        return false;
    const auto from = at - live.begin();
    const auto to = from + step;
    if (step == 0 || to < 0 || to >= static_cast<std::ptrdiff_t>(live.size()))
        return false;
    std::swap(live[static_cast<std::size_t>(from)], live[static_cast<std::size_t>(to)]);
    live.insert(live.end(), removed.begin(), removed.end());
    return save_hosts(id, live);
}

bool Model::set_source_host_enabled(std::int64_t id, std::string_view url, bool enabled)
{
    std::vector<SourceHost> live, removed;
    if (!editable_hosts(id, &live, &removed))
        return false;
    const auto at = find_host(live, url);
    if (at == live.end())
        return false;
    if (!enabled && at->enabled && enabled_hosts(live) == 1)
    {
        notify(Level::warning, NoticeCode::keep_one_address);
        return false;
    }
    at->enabled = enabled;
    // Turning it back on is the person's answer to the sign-in change.
    if (enabled)
        at->flags &= ~kHostCredentialsChanged;
    live.insert(live.end(), removed.begin(), removed.end());
    return save_hosts(id, live);
}

bool Model::remove_source_host(std::int64_t id, std::string_view url)
{
    std::vector<SourceHost> live, removed;
    if (!editable_hosts(id, &live, &removed))
        return false;
    const auto at = find_host(live, url);
    if (at == live.end())
        return false;
    if (at->enabled && enabled_hosts(live) == 1)
    {
        notify(Level::warning, NoticeCode::keep_one_address);
        return false;
    }
    // Kept hidden, newest last, so saved channel addresses on it still move to one in use.
    SourceHost gone = *at;
    gone.flags |= kHostRemoved;
    gone.enabled = false;
    live.erase(at);
    live.insert(live.end(), removed.begin(), removed.end());
    live.push_back(std::move(gone));
    return save_hosts(id, live);
}

bool Model::prompt_source_host(std::int64_t id, std::string url)
{
    const auto *source = saved_source(id);
    if (!source || source->kind != 2 || !require_parent())
        return false;
    if (!keyboard_ready_)
    {
        notify(Level::warning, NoticeCode::keyboard_unavailable);
        return false;
    }
    if (iptv_ime_busy() || account_step_ != AccountStep::none)
    {
        notify(Level::warning, NoticeCode::finish_form);
        return false;
    }
    host_edit_source_ = id;
    host_edit_url_ = std::move(url);
    iptv_ime_request_prompt(host_edit_url_.c_str(), tr("Server address"),
                            "http(s)://provider.example:port", IPTV_IME_BUFFER_CHARACTERS,
                            &Model::on_source_host, this);
    return true;
}

void Model::on_source_host(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    (void)model.replace_source_host(model.host_edit_source_, model.host_edit_url_, text);
}

// Stored URLs name the address of their day: they are moved to the one in use.
void Model::apply_routes(PlayRequest &request) const
{
    const SavedSource *row = nullptr;
    for (const auto &source : sources_)
        if (source.kind == 2 && source.fingerprint == request.source_id && request.source_id)
            row = &source;
    if (!row || !routes_.routed(row->id))
        return;
    const auto candidates = expand_candidates(routes_.aliases(row->id), routes_.order(row->id),
                                              request.urls, request.credential_origin);
    if (candidates.bases.empty())
        return;
    request.source_row = row->id;
    request.urls = candidates.urls;
    request.candidate_origins = candidates.origins;
    request.host_bases = candidates.bases;
    diag::event("play candidates: %zu over %zu server addresses", request.urls.size(),
                request.host_bases.size());
}

void Model::report_playback_host(const PlayRequest &request, unsigned selected,
                                 std::string_view hop_url)
{
    if (request.source_row == 0 || selected == 0 || selected > request.urls.size())
        return;
    const std::string_view url = hop_url.empty() ? request.urls[selected - 1] : hop_url;
    for (const auto &host : routes_.order(request.source_row))
        if (iptv::UrlOnBase(url, host) != std::string::npos)
        {
            routes_.report_ok(request.source_row, host, platform::unix_time(), true);
            return;
        }
}

const SavedSource *Model::saved_source(std::int64_t id) const
{
    for (const auto &source : sources_)
        if (source.id == id)
            return &source;
    return nullptr;
}

void Model::select_source_record(const SavedSource &source)
{
    drop_queued_refresh();
    stop_probe();
    cancel_source_check(ModelStatus::check_stopped_source);
    clear_home_playback();
    stop_search_lists();
    vod_refetch_.clear();
    const bool changed = selected_source_id_ != source.id;
    if (changed)
    {
        update_left_ = false;
        for (auto *library : {&vod_, &search_movies_, &search_shows_})
            library->take_back(false); // of the source left
    }
    selected_source_id_ = source.id;
    active_source_ = static_cast<iptv::SourceKind>(source.kind);
    schedule_ = source.schedule;
    if (source.kind == 1)
        custom_url_ = source.url;
    if (source.kind == 2)
        xtream_ = {source.url, source.username, source.password};
    if (source.kind == 3)
        portal_ = {source.url, source.mac, source.user_agent, source.referrer,
                   source.extra_headers};
    if (source.kind >= 4)
        local_source_ = source;
    vod_.configure(source.kind == 2 ? xtream_ : iptv::XtreamCredentials{}, paths().catalog,
                   schedule_, source.user_agent, source.referrer, source.extra_headers,
                   source.kind == 2 ? source_id(active_source_) : 0, source.id);
    if (source.kind == 1)
        vod_.configure_playlist(&catalog_);
    refresh_counts();
    if (changed)
    {
        view.vod_kind = -1;
        view.vod_focus = 0;
        view.vod_category.clear();
        view.vod_series.clear();
        view.vod_series_name.clear();
        view.vod_series_cover.clear();
        view.vod_series_group.clear();
        view.vod_series_adult = false;
        view.vod_query.clear();
        view.vod_all = false;
    }
}

bool Model::refresh_needed() const
{
    if (playlist_cache_needs_refresh_)
        return true;
    if (catalog_loaded_ && schedule_ == RefreshSchedule::manual)
        return false;
    return !catalog_loaded_ || refresh_due(schedule_, saved_unix_, platform::unix_time());
}

void Model::apply_source_http(PlayRequest &request) const
{
    request.library_source = selected_source_id_;
    if (const auto *source = saved_source(selected_source_id_))
    {
        request.extra_headers = source->extra_headers;
        // USB lists have no HTTP origin; playback scopes to each initial stream URL.
        if (!usb_playlist_path(source->url) && !request.extra_headers.empty() &&
            request.credential_origin.empty())
            request.credential_origin = source->url;
        if (request.user_agent.empty())
            request.user_agent = source->user_agent;
        if (request.referrer.empty())
            request.referrer = source->referrer;
    }
}

bool Model::source_change_allowed()
{
    if (!require_parent())
        return false;
    if (refreshing())
    {
        notify(Level::warning, NoticeCode::update_running_edit);
        return false;
    }
    if (iptv_ime_busy() || account_step_ != AccountStep::none)
    {
        notify(Level::warning, NoticeCode::finish_form);
        return false;
    }
    return true;
}

bool Model::source_form_allowed()
{
    if (!source_change_allowed())
        return false;
    if (!keyboard_ready_)
    {
        notify(Level::warning, NoticeCode::keyboard_unavailable);
        return false;
    }
    return true;
}

bool Model::edit_source_http(std::int64_t id)
{
    if (!source_form_allowed())
        return false;
    const auto *source = saved_source(id);
    if (!source || source->kind == 0)
        return false;
    if (source->user_agent.size() > IPTV_IME_BUFFER_CHARACTERS ||
        source->referrer.size() > IPTV_IME_BUFFER_CHARACTERS)
    {
        notify(Level::warning, NoticeCode::long_http_settings);
        return false;
    }
    http_form_ = *source;
    account_step_ = AccountStep::http_user_agent;
    account_prompt_pending_ = true;
    return true;
}

bool Model::set_source_user_agent(std::int64_t id, const std::string &user_agent)
{
    if (!source_change_allowed())
        return false;
    const auto *source = saved_source(id);
    if (!source || source->kind == 0)
        return false;
    auto updated = *source;
    updated.user_agent = user_agent;
    return commit_source(std::move(updated), false);
}

void Model::on_http_user_agent(const char *text, void *self)
{
    if (!self)
        return;
    auto &model = *static_cast<Model *>(self);
    if (!text)
    {
        model.account_step_ = AccountStep::none;
        model.http_form_ = {};
        return;
    }
    model.http_form_.user_agent = text;
    model.account_step_ = AccountStep::http_referrer;
    model.account_prompt_pending_ = true;
}

void Model::on_http_referrer(const char *text, void *self)
{
    if (!self)
        return;
    auto &model = *static_cast<Model *>(self);
    if (!text)
    {
        model.account_step_ = AccountStep::none;
        model.http_form_ = {};
        return;
    }
    model.http_form_.referrer = text;
    model.account_step_ = AccountStep::http_extra;
    model.account_prompt_pending_ = true;
}

void Model::on_http_extra(const char *text, void *self)
{
    if (!self)
        return;
    auto &model = *static_cast<Model *>(self);
    if (!text)
    {
        model.account_step_ = AccountStep::none;
        model.http_form_ = {};
        return;
    }
    const std::string line(text);
    if (!line.empty())
    {
        std::vector<iptv::http::NamedHeader> incoming, existing;
        bool valid = line == "-";
        std::string updated;
        if (!valid && line.find('\n') == line.npos &&
            iptv::http::ParseExtraHeaders(line, &incoming) && incoming.size() == 1 &&
            iptv::http::ParseExtraHeaders(model.http_form_.extra_headers, &existing))
        {
            const auto lower = [](std::string value)
            {
                for (char &c : value)
                    if (c >= 'A' && c <= 'Z')
                        c += 'a' - 'A';
                return value;
            };
            for (const auto &field : existing)
                if (lower(field.name) != lower(incoming[0].name))
                    updated += field.name + ": " + field.value + "\n";
            updated += incoming[0].name + ": " + incoming[0].value;
            valid = iptv::http::ParseExtraHeaders(updated);
        }
        if (valid)
            model.http_form_.extra_headers = std::move(updated);
        else
            model.notify(Level::warning, NoticeCode::invalid_header);
        model.account_prompt_pending_ = true;
        return;
    }
    model.account_step_ = AccountStep::none;
    model.commit_source(model.http_form_);
    model.http_form_ = {};
}

void Model::warn_account_expiry()
{
    const auto *source = saved_source(selected_source_id_);
    if (!source || source->kind != 2)
        return;
    const int days = account_expiry_notice(source->account, platform::unix_time());
    if (days)
        notify(Level::warning, days < 0 ? NoticeCode::expiry_passed : NoticeCode::expiry_soon, {},
               {say(ModelStatus::expiry_detail, {source->name})});
}

void Model::use_saved_source(std::int64_t id)
{
    drop_search_result();
    if (refresh_running())
    {
        notify(Level::warning, NoticeCode::update_running_choose);
        return;
    }
    const auto *source = saved_source(id);
    if (source == nullptr || source->kind > 5 || !source_prefs(id).enabled)
        return;
    const bool no_source = source->kind == 0;
    if (!no_source && source->url.empty())
    {
        edit_saved_source(id);
        return;
    }
    if (!library_.select_source(id))
    {
        notify(Level::error, NoticeCode::source_choice_not_saved);
        if (!no_source)
            return;
    }
    if (id <= 3)
        (void)iptv::SaveActiveSource(path("iptv-active-source-v1.txt"),
                                     static_cast<iptv::SourceKind>(source->kind));
    if (no_source)
    {
        const bool changed = id != selected_source_id_;
        if (changed)
            drop_open();
        else
            leave_open();
        show_source(id);
        if (changed)
            show_list(nullptr);
        catalog_failed_ = false;
        catalog_error_ = {};
        set_status(ModelStatus::no_source, Level::ready);
        set_source_text(say(ModelStatus::no_channels_yet), say(ModelStatus::add_source));
        return;
    }
    if (opening_ && opening_->source == id)
    {
        opening_->reason = Opening::For::choice; // on its way already
        return;
    }
    // Without a list in memory its file is read too: an earlier try may have been given up.
    if (id != selected_source_id_ || !catalog_loaded_ || newer_list_saved() || reread_dropped_)
        begin_open(id, Opening::For::choice);
    else
    {
        leave_open(); // back to the one still on screen
        show_source(id);
    }
    if (!opening_)
        finish_open(Opening::For::choice, std::exchange(update_left_, false));
}

void Model::add_source(iptv::SourceKind kind)
{
    if (!require_parent() || iptv_ime_busy())
        return;
    if (refreshing())
    {
        notify(Level::warning, NoticeCode::update_running_edit);
        return;
    }
    if (kind == iptv::SourceKind::BuiltIn || !keyboard_ready_)
        return;
    if (kind == iptv::SourceKind::Custom)
        iptv_ime_request_prompt("", tr("Playlist address"), "http(s)://host/playlist.m3u",
                                IPTV_IME_BUFFER_CHARACTERS, &Model::on_custom_url, this);
    else
        edit_source(kind);
    editing_source_id_ = 0;
    if (kind == iptv::SourceKind::Xtream)
        account_form_ = {};
    if (kind == iptv::SourceKind::Portal)
        portal_form_ = {};
    if (kind == iptv::SourceKind::HDHomeRun || kind == iptv::SourceKind::Tvheadend)
    {
        local_form_ = {};
        local_form_.kind = static_cast<int>(kind);
    }
}

void Model::edit_saved_source(std::int64_t id)
{
    if (!require_parent() || iptv_ime_busy())
        return;
    const auto *source = saved_source(id);
    if (source != nullptr && refreshing())
    {
        notify(Level::warning, NoticeCode::update_running_edit);
        return;
    }
    if (source == nullptr || source->kind == 0 || source->kind > 5 || !keyboard_ready_)
        return;
    const auto copy = *source;
    if (copy.kind == 1)
        iptv_ime_request_prompt(copy.url.c_str(), tr("Playlist address"),
                                "http(s)://host/playlist.m3u", IPTV_IME_BUFFER_CHARACTERS,
                                &Model::on_custom_url, this);
    else
        edit_source(static_cast<iptv::SourceKind>(source->kind));
    editing_source_id_ = id;
    if (copy.kind == 2)
        account_form_ = {copy.url, copy.username, copy.password};
    if (copy.kind == 3)
        portal_form_ = {copy.url, copy.mac};
    if (copy.kind >= 4)
        local_form_ = copy;
}

void Model::on_local_address(const char *text, void *self)
{
    auto &model = *static_cast<Model *>(self);
    if (!text || !local_tv_address(text, &model.local_form_.url))
    {
        model.account_step_ = AccountStep::none;
        model.notify(Level::error, NoticeCode::tv_server_unusable);
        return;
    }
    if (model.local_form_.kind == 4)
        model.commit_local_form();
    else
    {
        model.account_step_ = AccountStep::local_username;
        model.account_prompt_pending_ = true;
    }
}

void Model::on_local_username(const char *text, void *self)
{
    auto &model = *static_cast<Model *>(self);
    if (!text)
    {
        model.account_step_ = AccountStep::none;
        return;
    }
    model.local_form_.username = text;
    if (model.local_form_.username.empty())
    {
        model.local_form_.password.clear();
        model.commit_local_form();
    }
    else
    {
        model.account_step_ = AccountStep::local_password;
        model.account_prompt_pending_ = true;
    }
}

void Model::on_local_password(const char *text, void *self)
{
    auto &model = *static_cast<Model *>(self);
    if (!text)
    {
        model.account_step_ = AccountStep::none;
        return;
    }
    model.local_form_.password = text;
    model.commit_local_form();
}

void Model::commit_local_form()
{
    account_step_ = AccountStep::none;
    local_form_.id = editing_source_id_;
    if (!valid_source(local_form_, true))
        notify(Level::error, NoticeCode::tv_server_not_saved);
    else
        (void)commit_source(local_form_);
    local_form_ = {};
}

bool Model::save_source_form(std::string_view url, const iptv::XtreamCredentials *account)
{
    SavedSource source;
    if (const auto *previous = saved_source(editing_source_id_))
        source = *previous;
    source.id = editing_source_id_;
    source.kind = account != nullptr ? 2 : 1;
    source.url = url;
    if (account != nullptr)
    {
        source.username = account->username;
        source.password = account->password;
    }
    return commit_source(std::move(source));
}

bool Model::commit_source(SavedSource source, bool activate)
{
    if (!require_parent())
        return false;
    std::int64_t duplicate = 0;
    if (!library_.save_source(&source, 0, &duplicate))
    {
        std::vector<StatusLine<ModelStatus>> body;
        if (const auto *other = duplicate ? saved_source(duplicate) : nullptr)
            body.push_back(say(ModelStatus::already_saved, {other->name}));
        notify(Level::error, NoticeCode::source_not_saved, {}, std::move(body));
        return false;
    }
    reload_sources();
    // The stored record, never the caller's copy, carries the address and identity.
    const auto *found = saved_source(source.id);
    const SavedSource stored = found ? *found : source;
    const bool chosen = source.id == chosen_source_id();
    if (source.id == selected_source_id_)
    {
        const bool update = refresh_job_ && refresh_job_->queued();
        select_source_record(stored);
        // The list of another account or playlist is not this source's any more: it goes at once.
        if (stored.fingerprint != catalog_.source_id)
        {
            show_list(nullptr);
            if (opening_ && !chosen && !activate)
            {
                show_source(opening_->source); // nothing on screen to keep until it is in
                show_list(nullptr);
            }
        }
        if (chosen || activate) // its list again, with what follows from the new record
        {
            begin_open(source.id, Opening::For::choice);
            if (opening_)
                opening_->refresh |= update;
        }
    }
    else if (chosen && opening_)
        submit_open();
    // Saved, but an Off source is not used until it is turned on.
    if (!chosen && source.id != selected_source_id_ && !source_prefs(source.id).enabled)
    {
        notify(Level::ready, NoticeCode::source_saved_off);
        ++revision_;
    }
    else if (activate || chosen)
        use_saved_source(source.id);
    else
        ++revision_;
    return true;
}

void Model::on_portal_address(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    if (!portal_endpoint(text, &model.portal_form_.url))
    {
        model.account_step_ = AccountStep::none;
        model.notify(Level::error, NoticeCode::portal_unusable);
        return;
    }
    model.account_step_ = AccountStep::portal_mac;
    model.account_prompt_pending_ = true;
}

void Model::on_portal_mac(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    model.account_step_ = AccountStep::none;
    if (!portal_mac(text, &model.portal_form_.mac))
    {
        model.notify(Level::error, NoticeCode::mac_unusable);
        return;
    }
    SavedSource source;
    if (const auto *previous = model.saved_source(model.editing_source_id_))
        source = *previous;
    source.id = model.editing_source_id_;
    source.kind = 3;
    source.url = model.portal_form_.url;
    source.mac = model.portal_form_.mac;
    (void)model.commit_source(std::move(source));
    model.portal_form_ = {};
}

// All that was saved for one added source: its channel list, and every file named after that one.
void Model::remove_cache_files(const SourcePaths &paths)
{
    const auto &cache = paths.catalog;
    std::vector<std::string> files;
    for (const char *suffix : {"", "-journal", "-wal", "-shm", ".bak", ".bak-journal", ".new"})
        files.push_back(cache + suffix);
    const auto folder = cache.substr(0, cache.find_last_of('/')), prefix = paths.prefix();
    if (DIR *entries = opendir(folder.c_str()))
    {
        while (const auto *entry = readdir(entries))
            if (auto file = folder + "/" + entry->d_name; file.starts_with(prefix))
                files.push_back(std::move(file));
        closedir(entries);
    }
    else // no listing: the names known without one, so all but single shows' episodes
        for (const auto &list : {paths.vod(VodKind::movies, {}), paths.vod(VodKind::series, {}),
                                 paths.guide, paths.checks})
            for (const char *suffix : {"", "-journal", ".bak", ".bak-journal", ".new"})
                files.push_back(list + suffix);
    for (const auto &file : files)
        (void)std::remove(file.c_str());
}

struct Model::RemoveFilesJob final : jobs::Job
{
    RemoveFilesJob(CacheGate *gate, SourcePaths paths)
        : Job(jobs::JobClass::remove_files), gate(gate), paths(std::move(paths))
    {
    }
    CacheGate *gate;
    SourcePaths paths;
    void run() override
    {
        gate->wait_until_free(paths.catalog);
        remove_cache_files(paths);
    }
};
bool Model::removing_files() const
{
    return std::any_of(removals_.begin(), removals_.end(),
                       [](const auto &job) { return !job->ended(); });
}

bool Model::remove_source(std::int64_t id)
{
    if (!require_parent())
        return false;
    if (refresh_running())
    {
        notify(Level::warning, NoticeCode::update_running_choose);
        return false;
    }
    const auto *source = saved_source(id);
    if (source == nullptr || id <= 1 || source->kind == 0 || source->url.empty())
        return false;
    // A download let go before its save never touches the files, and a save past stopping is
    // ended, or it would bring them back. They are deleted once free, off the UI thread.
    const bool shown = id == selected_source_id_, chosen = id == chosen_source_id();
    if (shown)
    {
        drop_queued_refresh();
        release_workers();
    }
    else
        stop_discovery();
    const auto paths = SourcePaths::of(cache_dir_, id, static_cast<iptv::SourceKind>(source->kind));
    const auto &files = paths.catalog;
    interrupt_files(files);
    // Check results not handed to a job yet would bring its checks file back.
    std::erase_if(check_batches_,
                  [&](const CheckBatch &batch) { return batch.path.starts_with(files); });
    if (check_path_.starts_with(files))
        check_rows_.clear();
    if (id >= 2 && id <= 4)
    {
        auto empty = original_source(id);
        if (!library_.save_source(&empty))
            return false;
        // The trigger turns a reset slot on; again here in case it was dropped.
        (void)library_.set_source_enabled(id, true);
        // The slot stays, so its history goes here; the delete trigger covers other ids.
        (void)library_.clear_channel_history(id);
        observed_set_ = observed_order_ = 0;
        if (id == 2)
            (void)std::remove(path("iptv-custom-source-v1.txt").c_str());
        else if (id == 3)
            (void)std::remove(path("prosperotv-xtream-v1.txt").c_str());
    }
    else
    {
        if (!library_.remove_source(id))
            return false;
        // An original slot's stay, as the slot does. Admitted once no alive job has a file of
        // the source. Files left by a crash before this ends stay; a restore brings back the
        // id sequence, so a row given the same id again could find them.
        // TODO(L4): cancel_class(any, id) here once several sources run jobs at once.
        auto removal = std::make_shared<RemoveFilesJob>(&cache_gate_, paths);
        jobs_.submit(removal, {paths.catalog});
        jobs_.admit_now(removal);
        removals_.push_back(std::move(removal));
        std::erase_if(interrupted_saves_,
                      [&](const auto &list) { return list.first.starts_with(files); });
    }
    health_.erase(id);
    list_unix_.erase(id);
    reload_sources();
    if (shown)
    {
        switch (active_source_)
        {
        case iptv::SourceKind::Custom:
            custom_url_.clear();
            break;
        case iptv::SourceKind::Xtream:
            xtream_ = {};
            break;
        case iptv::SourceKind::Portal:
            portal_ = {};
            break;
        case iptv::SourceKind::HDHomeRun:
        case iptv::SourceKind::Tvheadend:
            local_source_ = {};
            break;
        case iptv::SourceKind::BuiltIn:
            break;
        }
    }
    if (chosen)
        use_saved_source(1);
    else if (shown)
    {
        show_source(opening_->source); // nothing on screen to keep until it is in
        show_list(nullptr);
        catalog_failed_ = false;
        catalog_error_ = {};
        set_status(ModelStatus::loading, Level::busy);
    }
    else
        ++revision_;
    return true;
}

bool Model::set_schedule(std::int64_t id, RefreshSchedule schedule)
{
    if (!require_parent())
        return false;
    const auto *source = saved_source(id);
    if (source == nullptr)
        return false;
    auto next = *source;
    next.schedule = schedule;
    if (!library_.save_source(&next))
        return false;
    reload_sources();
    if (id == selected_source_id_)
    {
        schedule_ = schedule;
        vod_.configure(
            active_source_ == iptv::SourceKind::Xtream ? xtream_ : iptv::XtreamCredentials{},
            paths().catalog, schedule_, next.user_agent, next.referrer, next.extra_headers,
            active_source_ == iptv::SourceKind::Xtream ? source_id(active_source_) : 0, id);
        if (active_source_ == iptv::SourceKind::Custom)
            vod_.configure_playlist(&catalog_);
    }
    ++revision_;
    return true;
}

bool Model::play_vod(unsigned index)
{
    if (vod_.kind() == VodKind::series || pin_prompt() || !vod_allowed(index))
        return false;
    const auto item = vod_.catalog()[index];
    return queue_vod(item, vod_.kind() == VodKind::episodes ? vod_.series() : std::string());
}
std::optional<Model::SeriesResume> Model::series_resume() const
{
    if (vod_.kind() != VodKind::episodes)
        return std::nullopt;
    const auto saved =
        library_.last_series_episode(selected_source_id_, source_id(active_source_), vod_.series());
    // What Home asks of the same snapshot: a hidden category or channel takes the
    // show out of reach even from inside its episode list.
    if (!saved || !home_vod_allowed(*saved))
        return std::nullopt;
    // An episode watched to its end keeps no position, and so does the next one
    // an autoplay queued: either way the show carries on from a start.
    const auto at = vod_.catalog().Find(saved->channel.id);
    if (at == iptv::Catalog::npos || !vod_allowed(static_cast<unsigned>(at)))
        return std::nullopt;
    return SeriesResume{static_cast<unsigned>(at), saved->position_us};
}
bool Model::play_series_resume()
{
    const auto resume = series_resume();
    return resume && play_vod(resume->index);
}
bool Model::queue_vod(const iptv::ChannelView &item, const std::string &series, bool inherit_series)
{
    if (!playback_allowed())
        return false;
    if (inherit_series)
        clear_home_playback();
    auto snapshot = item.Copy();
    if (inherit_series && !series.empty())
    {
        snapshot.group_title = view.vod_series_group;
        snapshot.adult = snapshot.adult || view.vod_series_adult;
        if (!view.vod_series_name.empty())
            snapshot.name = view.vod_series_name + " / " + snapshot.name;
    }
    if (!library_.remember_vod(selected_source_id_, source_id(active_source_), snapshot, series,
                               static_cast<std::int64_t>(platform::unix_time())))
        notify(Level::warning, NoticeCode::continue_not_saved);
    sleep_timer.wake();
    play_request_ = {};
    play_request_.channel_id = item.id;
    play_request_.channel_name = item.name;
    play_request_.urls = {std::string(item.url)};
    for (const auto url : item.alternate_urls)
        if (!url.empty())
            play_request_.urls.emplace_back(url);
    play_request_.source_id = item.source_id;
    play_request_.user_agent = item.http_user_agent;
    play_request_.referrer = item.http_referrer;
    apply_source_http(play_request_);
    play_request_.record_channel_result = false;
    play_request_.on_demand = true;
    play_request_.start_position_us = library_.playback_progress(item.id).first;
    play_request_.series_id = series;
    play_requested_ = true;
    return true;
}
bool Model::save_vod_progress(std::string_view id, std::uint64_t position_us,
                              std::uint64_t duration_us)
{
    const bool saved = library_.save_playback_progress(id, position_us, duration_us);
    if (saved)
        ++revision_;
    return saved;
}

bool Model::finish_vod(const PlayRequest &request, std::uint64_t position_us,
                       std::uint64_t duration_us, bool completed)
{
    if (!request.on_demand)
        return false;
    if (!save_vod_progress(request.channel_id, completed ? 0 : position_us, duration_us))
        notify(Level::error, NoticeCode::position_not_saved);
    if (completed && !sleep_timer.sleeping() && home_source_ != 0)
        return next_home_episode(request);
    if (!completed || sleep_timer.sleeping() || request.source_id != source_id(active_source_) ||
        vod_.kind() != VodKind::episodes || request.series_id != vod_.series())
        return false;
    const auto &catalog = vod_.catalog();
    const auto current = catalog.Find(request.channel_id);
    if (current == iptv::Catalog::npos)
        return false;
    unsigned next = static_cast<unsigned>(catalog.size());
    for (unsigned i = 0; i < catalog.size(); ++i)
        if (catalog[i].source_line > catalog[current].source_line &&
            (next == catalog.size() || catalog[i].source_line < catalog[next].source_line))
            next = i;
    // Do not skip a locked episode to autoplay something later in the series.
    return next < catalog.size() && play_vod(next);
}

bool Model::ask_vod_query()
{
    if (!keyboard_ready_)
        return false;
    vod_query_source_ = shown_source();
    iptv_ime_request_prompt(view.vod_query.c_str(), tr("Search on demand"),
                            tr("Movie, show or episode title"), IPTV_IME_BUFFER_CHARACTERS,
                            &Model::on_vod_query, this);
    return true;
}
void Model::on_vod_query(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    if (model.vod_query_source_ != model.shown_source())
        return; // a title of the source it was asked on
    model.view.vod_query = text;
    model.view.vod_focus = 0;
    ++model.revision_;
}

void Model::set_hide_failed(bool hide)
{
    if (hide_failed_ == hide)
        return;
    hide_failed_ = hide;
    mark_visibility();
    recount_groups();
    rebuild_visible();
}

bool Model::check_sleep_timer()
{
    if (!sleep_timer.expire(platform::monotonic_us()))
        return false;
    play_requested_ = false;
    play_request_ = {};
    notify(Level::ready, NoticeCode::sleep_finished);
    return true;
}

void Model::resume_last(bool enabled)
{
    if (sleep_timer.sleeping())
        return;
    if (resume_attempted_)
        return;
    if (!enabled)
    {
        resume_attempted_ = true;
        return;
    }
    if (!has_catalog() || results_due()) // it may be the one that just failed
        return;
    resume_attempted_ = true;
    const auto last = library_.last_channel();
    if (last.second.empty() && user_.recent_channel_ids.empty())
        return;
    const auto index =
        catalog_.Find(last.second.empty() ? user_.recent_channel_ids.front() : last.second);
    if (index == iptv::Catalog::npos || (marks_[index] & 4u) != 0 ||
        catalog_[index].playback_status == iptv::PlaybackStatus::failed)
        return;
    (void)play(static_cast<unsigned>(index));
}

void Model::mark_visibility()
{
    protected_categories_.clear();
    if (marks_.size() != catalog_.size())
        return;
    std::map<std::string, unsigned> categories;
    for (std::size_t i = 0; i < catalog_.size(); ++i)
    {
        marks_[i] &= static_cast<std::uint8_t>(~4u);
        const auto channel = catalog_[i];
        const bool allowed =
            channel.media_kind == iptv::MediaKind::live && content_allowed(channel);
        if (allowed && !parental_.unlocked())
        {
            if (!channel.group_title.empty())
                ++categories[std::string(channel.group_title)];
            for (const auto group : channel.alternate_group_titles)
                if (!group.empty() && group != channel.group_title)
                    ++categories[std::string(group)];
        }
        bool hidden = !allowed || hidden_channels_.contains(std::string(channel.id)) ||
                      (hide_failed_ && channel.playback_status == iptv::PlaybackStatus::failed);
        if (!hidden_categories_.empty())
        {
            hidden = hidden || category_hidden(channel.group_title);
            for (const auto category : channel.alternate_group_titles)
                hidden = hidden || category_hidden(category);
        }
        if (hidden)
            marks_[i] |= 4u;
    }
    for (auto &[category, count] : categories)
        protected_categories_.push_back({std::move(category), count});
}

bool Model::move_channel(std::string_view id, int direction)
{
    if (group_ == Group::recently_added || group_ == Group::most_watched)
        return false;
    if (direction != -1 && direction != 1)
        return false;
    const int from = position_of(id);
    const int to = from + direction;
    if (from < 0 || to < 0 || to >= static_cast<int>(visible_count_))
        return false;
    const bool favorites = group_ == Group::favorites;
    auto order = favorites ? favorite_order_ : channel_order_;
    std::erase_if(order,
                  [&](const auto &saved)
                  {
                      const auto at = catalog_.Find(saved);
                      return at == iptv::Catalog::npos ||
                             catalog_[at].media_kind != iptv::MediaKind::live;
                  });
    std::unordered_set<std::string> known(order.begin(), order.end());
    for (const auto at : index_.order)
        if (catalog_[at].media_kind == iptv::MediaKind::live &&
            (!favorites || is_favorite(catalog_[at])) &&
            known.insert(std::string(catalog_[at].id)).second)
            order.emplace_back(catalog_[at].id);
    const auto neighbor = catalog_[visible_[static_cast<unsigned>(to)]].id;
    const auto first = std::find(order.begin(), order.end(), id);
    const auto second = std::find(order.begin(), order.end(), neighbor);
    if (first == order.end() || second == order.end())
        return false;
    std::iter_swap(first, second);
    if (!library_.save_channel_order(source_id(active_source_), favorites, order))
        return false;
    (favorites ? favorite_order_ : channel_order_) = std::move(order);
    rebuild_visible();
    return true;
}

bool Model::reset_channel_order()
{
    if (group_ == Group::recently_added || group_ == Group::most_watched)
        return false;
    const bool favorites = group_ == Group::favorites;
    if (!library_.save_channel_order(source_id(active_source_), favorites, {}))
        return false;
    (favorites ? favorite_order_ : channel_order_).clear();
    rebuild_visible();
    return true;
}

bool Model::rename_channel(std::string_view id, std::string_view name)
{
    const auto at = catalog_.Find(id);
    if (at == iptv::Catalog::npos || !content_allowed(catalog_[at]) ||
        catalog_[at].media_kind != iptv::MediaKind::live ||
        !library_.rename_channel(source_id(active_source_), id, name))
        return false;
    channel_names_ = library_.channel_names(source_id(active_source_));
    index_.build(catalog_, channel_names_);
    rebuild_visible();
    return true;
}

bool Model::key_shown(const ChannelKey &channel) const
{
    return catalog_loaded_ && channel.row == selected_source_id_ &&
           channel.source_id == source_id(active_source_);
}
bool Model::key_saved(const ChannelKey &channel) const
{
    const auto *source = saved_source(channel.row);
    return source != nullptr && !source->url.empty() && source->fingerprint == channel.source_id;
}
bool Model::rename_channel(const ChannelKey &channel, std::string_view name)
{
    if (key_shown(channel) && catalog_.Find(channel.id) != iptv::Catalog::npos)
        return rename_channel(channel.id, name);
    return (key_shown(channel) || key_saved(channel)) &&
           library_.rename_channel(channel.source_id, channel.id, name);
}

bool Model::hide_channel(std::string_view id, bool hidden)
{
    const auto at = catalog_.Find(id);
    if (at == iptv::Catalog::npos || !content_allowed(catalog_[at]) ||
        catalog_[at].media_kind != iptv::MediaKind::live ||
        !library_.hide_channel(source_id(active_source_), id, hidden))
        return false;
    hidden_channels_ = library_.hidden_channels(source_id(active_source_));
    mark_visibility();
    recount_groups();
    rebuild_visible();
    return true;
}

std::vector<unsigned> Model::hidden_channels() const
{
    std::vector<unsigned> result;
    for (const auto at : index_.order)
        if (catalog_[at].media_kind == iptv::MediaKind::live &&
            hidden_channels_.contains(std::string(catalog_[at].id)) &&
            content_allowed(catalog_[at]))
            result.push_back(at);
    return result;
}

void Model::set_provider_category(std::string_view category)
{
    provider_category_ = category;
    rebuild_visible();
}

bool Model::category_hidden(std::string_view category) const
{
    for (category = category_trim(category); !category.empty();
         category = category_parent(category))
        if (hidden_categories_.contains(std::string(category)))
            return true;
    return false;
}

bool Model::hide_category(std::string_view category, bool hidden)
{
    category = category_trim(category);
    if (!hidden && category_hidden(category_parent(category)))
        return false;
    const auto source = source_id(active_source_);
    if (!library_.hide_category(source, category, hidden))
        return false;
    if (source == category_source_) // written: it stands even if the read back fails
    {
        if (hidden)
            hidden_categories_.insert(std::string(category));
        else
            hidden_categories_.erase(std::string(category));
    }
    read_category_settings();
    mark_visibility();
    recount_groups();
    rebuild_visible();
    return true;
}

void Model::set_folder(std::string_view folder)
{
    folder_ = folder;
    folder_channels_ = library_.folder_channels(folder_);
    rebuild_visible();
}

bool Model::create_folder(std::string_view name)
{
    return library_.add_folder(name);
}

bool Model::rename_folder(std::string_view name, std::string_view replacement)
{
    if (!library_.rename_folder(name, replacement))
        return false;
    if (folder_ == name)
        set_folder(replacement);
    return true;
}

bool Model::remove_folder(std::string_view name)
{
    if (!library_.remove_folder(name))
        return false;
    if (folder_ == name)
        set_folder({});
    return true;
}

bool Model::in_folder(std::string_view folder, std::string_view channel) const
{
    return library_.folder_channels(folder).contains(std::string(channel));
}

bool Model::put_in_folder(std::string_view folder, unsigned index, bool included)
{
    if (index >= channel_count())
        return false;
    const bool previous = in_folder(folder, catalog_[index].id);
    if (!library_.put_in_folder(folder, catalog_[index].id, included))
        return false;
    if (included && !is_favorite(catalog_[index]) && toggle_favorite(index) != Starred::added)
    {
        (void)library_.put_in_folder(folder, catalog_[index].id, previous);
        return false;
    }
    if (folder_ == folder)
        set_folder(folder_);
    return true;
}
} // namespace ptv

namespace ptv
{
// The drives and their top-level playlists, listed off the UI thread.
struct Model::UsbScanJob final : jobs::Job
{
    UsbScanJob() : Job(jobs::JobClass::usb_scan)
    {
    }
    std::uint64_t number = 0, asked = 0;
    std::string root;
    // The answer, read once ended: only a scan that went through says there are no drives.
    std::vector<std::string> drives, playlists;
    bool scanned = false;
    bool held_back = false; // asked while a slow one is alive: never run
    void run() override
    {
        if (!checkpoint(jobs::point::read_open))
            return;
        drives = ptv::usb_drives(root);
        playlists = ptv::usb_playlists(root);
        scanned = !cancelled();
    }
};
std::uint64_t Model::scan_usb()
{
    return scan_usb(usb_root_);
}
// `root` as asked: "" is the namespace root, not usb_root().
std::uint64_t Model::scan_usb(std::string root)
{
    if (usb_scan_)
    {
        if (usb_scan_->root == root)
            return usb_scan_->number;
        usb_next_root_ = std::move(root); // once this one is taken in
        return usb_started_ + 1;
    }
    start_usb_scan(std::move(root), ++usb_started_);
    return usb_started_;
}
void Model::start_usb_scan(std::string root, std::uint64_t number)
{
    usb_scan_ = std::make_shared<UsbScanJob>();
    usb_scan_->number = number;
    usb_scan_->asked = platform::unix_time();
    usb_scan_->root = std::move(root);
    usb_scan_asked_us_ = platform::monotonic_us();
    if (usb_slow_)
    {
        usb_scan_->held_back = true; // answered by take_usb_scan
        return;
    }
    jobs_.run_now(usb_scan_); // a recording due in playback asks too
}
// An answer: the drives found, or none known (a scan let go, or one asked while it is alive).
void Model::take_usb_answer(UsbScanJob &job, bool timed_out)
{
    usb_taken_ = job.number;
    usb_drives_ = timed_out ? std::vector<std::string>{} : std::move(job.drives);
    usb_playlists_ = timed_out ? std::vector<std::string>{} : std::move(job.playlists);
    usb_scanned_root_ = job.root;
    usb_scanned_unix_ = job.asked;
    usb_timed_out_ = timed_out;
}
void Model::take_usb_scan()
{
    if (usb_slow_ && usb_slow_->ended())
        put_away(std::exchange(usb_slow_, {}));
    if (usb_scan_ && usb_scan_->held_back && !usb_slow_)
    {
        usb_scan_->held_back = false; // the slow one has ended: this one is scanned after all
        usb_scan_asked_us_ = platform::monotonic_us();
        jobs_.run_now(usb_scan_);
        return;
    }
    if (usb_scan_ && usb_scan_->held_back)
    {
        const auto job = std::exchange(usb_scan_, {}); // never run: nothing to put away
        take_usb_answer(*job, true);
        answered_usb_scan();
        return;
    }
    if (usb_scan_ && !usb_scan_->ended() &&
        platform::monotonic_us() - usb_scan_asked_us_ >= kUsbScanLimitUs)
    {
        // A drive that does not answer: let go, and no drive known. Its thread is kept until it
        // ends, outside the storage wait (poll_storage).
        diag::log("[usb] scan of \"%s\" let go after 10 s", usb_scan_->root.c_str());
        usb_slow_ = std::exchange(usb_scan_, {});
        jobs_.cancel(usb_slow_);
        take_usb_answer(*usb_slow_, true);
        answered_usb_scan();
        return;
    }
    if (!usb_scan_ || !usb_scan_->ended())
        return;
    auto job = std::exchange(usb_scan_, {});
    if (!job->ran() || job->let_go() || !job->scanned)
    {
        // Cut short (a close, an interrupt): not an answer. The same scan is asked again.
        auto root = job->root;
        const auto number = job->number;
        put_away(std::move(job));
        start_usb_scan(std::move(root), number);
        return;
    }
    take_usb_answer(*job, false);
    put_away(std::move(job));
    answered_usb_scan();
}
bool Model::usb_slow_alive() const
{
    return usb_slow_ && !usb_slow_->ended();
}
// Nothing waits for a scan across a close (playback) or another profile's library.
void Model::clear_usb_waits()
{
    usb_wait_ = 0;
    usb_schedules_.clear();
    usb_import_.clear();
}
void Model::answered_usb_scan()
{
    ++revision_;
    next_job_check_ = 0; // a recording due may wait for it
    if (usb_next_root_)
        (void)scan_usb(*std::exchange(usb_next_root_, std::nullopt));
    if (usb_wait_ == 0 || !usb_scanned(usb_wait_))
        return;
    if (usb_scanned_root_ != usb_root_) // the backup dialog's root
    {
        usb_wait_ = scan_usb();
        return;
    }
    usb_wait_ = 0;
    for (auto &asked : std::exchange(usb_schedules_, {}))
        (void)save_programme(asked);
    if (!usb_import_.empty())
        (void)import_found(std::exchange(usb_import_, {}));
}

// Imported once a scan has listed the drives.
bool Model::import_usb_playlist(const std::string &file)
{
    if (!require_parent() || refreshing() || !usb_playlist_path(file))
        return false;
    usb_import_ = file;
    usb_wait_ = scan_usb();
    return true;
}
bool Model::import_found(const std::string &file)
{
    if (refreshing())
        return false;
    if (std::find(usb_playlists_.begin(), usb_playlists_.end(), file) == usb_playlists_.end())
    {
        notify(Level::error, NoticeCode::usb_playlist_gone);
        return false;
    }
    for (const auto &source : sources_)
        if (source.kind == 1 && source.url == file)
        {
            // Off: turned on to be used. Another source is never refreshed in its place.
            if (!use_turning_on(source.id))
                return false;
            refresh();
            return true;
        }
    SavedSource source;
    source.kind = 1;
    source.name = file.substr(file.find_last_of('/') + 1);
    if (source.name.size() > 128)
        source.name.resize(128);
    source.url = file;
    source.schedule = RefreshSchedule::manual;
    return commit_source(std::move(source));
}
} // namespace ptv
