// ProsperoTV - Source selection and personal browsing lists.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/usb_playlist.hpp"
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
            out.sources.push_back(
                {source, library_.guide_url(source.id), library_.guide_mapping(source.id)});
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
    if (!library_.open(path("prosperotv-library.sqlite3")))
    {
        notify(Level::warning, tr("Library settings could not be opened"));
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
            notify(Level::warning, tr("A source could not be imported"));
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
    const auto last = library_.last_channel();
    if (const auto *previous = saved_source(last.first);
        settings.resume_last && previous != nullptr && previous->kind <= 5 &&
        !previous->url.empty())
        selected_source_id_ = last.first;
    // With no source chosen, or the third-party list an earlier version chose,
    // the first source set up is used instead.
    if (const auto *chosen = saved_source(selected_source_id_);
        chosen == nullptr || chosen->kind == 0)
        for (const auto &source : sources_)
            if (source.kind >= 1 && source.kind <= 5 && !source.url.empty())
            {
                selected_source_id_ = source.id;
                break;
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
    sources_ = library_.sources();
    sync_routes();
}

void Model::sync_routes()
{
    std::vector<std::int64_t> rows;
    for (const auto &source : sources_)
        if (source.kind == 2 && !source.hosts.empty())
        {
            routes_.configure(source.id, source.hosts);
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
        notify(Level::error, tr("The addresses could not be saved"));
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
        notify(Level::error, tr("That server address cannot be used"),
               tr("It must start with http:// or https://."));
        return false;
    }
    const auto at = url.empty() ? live.end() : find_host(live, url);
    if (!url.empty() && at == live.end())
        return false;
    for (auto host = live.begin(); host != live.end(); ++host)
        if (host != at && same_address(2, host->url, normalized))
        {
            notify(Level::warning, tr("This address is already in the list"));
            return false;
        }
    if (at == live.end() && live.size() >= kMaxHosts)
    {
        notify(Level::warning, tr("A source keeps up to 16 addresses"));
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
    return save_hosts(id, live);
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
        notify(Level::warning, tr("Keep at least one address turned on"),
               tr("Turn on or add another address first."));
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
        notify(Level::warning, tr("Keep at least one address turned on"),
               tr("Turn on or add another address first."));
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
        notify(Level::warning, tr("The keyboard is not available"),
               tr("Close ProsperoTV and open it again."));
        return false;
    }
    if (iptv_ime_busy() || account_step_ != AccountStep::none)
    {
        notify(Level::warning, tr("Finish the open form first"));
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
    cancel_source_check("Check stopped for source change");
    clear_home_playback();
    stop_search_lists();
    vod_refetch_.clear();
    const bool changed = selected_source_id_ != source.id;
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
    vod_.configure(source.kind == 2 ? xtream_ : iptv::XtreamCredentials{},
                   cache_path(active_source_), schedule_, source.user_agent, source.referrer,
                   source.extra_headers, source.kind == 2 ? source_id(active_source_) : 0,
                   source.id);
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
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then edit the source."));
        return false;
    }
    if (iptv_ime_busy() || account_step_ != AccountStep::none)
    {
        notify(Level::warning, tr("Finish the open form first"));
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
        notify(Level::warning, tr("The keyboard is not available"),
               tr("Close ProsperoTV and open it again."));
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
        notify(Level::warning, tr("Edit long HTTP settings from the paired phone"));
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
            model.notify(Level::warning, tr("Invalid HTTP header"));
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
        notify(Level::warning,
               days < 0 ? tr("Account expiry date has passed")
                        : tr("Account expires within a week"),
               source->name + ". " + tr("Check the account details in Sources."));
}

void Model::use_saved_source(std::int64_t id)
{
    if (refresh_running())
    {
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then choose a source."));
        return;
    }
    const auto *source = saved_source(id);
    if (source == nullptr || source->kind > 5)
        return;
    const bool no_source = source->kind == 0;
    if (!no_source && source->url.empty())
    {
        edit_saved_source(id);
        return;
    }
    if (!library_.select_source(id))
    {
        notify(Level::error, tr("The source choice could not be saved"));
        if (!no_source)
            return;
    }
    const bool changed = id != selected_source_id_;
    select_source_record(*source);
    if (changed)
    {
        provider_category_.clear();
        load_cache();
    }
    if (id <= 3)
        (void)iptv::SaveActiveSource(path("iptv-active-source-v1.txt"), active_source_);
    if (no_source)
    {
        catalog_failed_ = false;
        catalog_error_.clear();
        set_status(tr("No source"), Level::ready);
        set_source_text(tr("No channels yet"), tr("Add a playlist or account on the Sources tab."));
        return;
    }
    set_source_text(source->name, catalog_loaded_ ? tr("Showing the saved channel list.")
                                                  : tr("Downloading the first copy."));
    if (refresh_needed())
        refresh();
    else
        set_status(tr("Saved copy"), Level::ready);
    warn_account_expiry();
}

void Model::add_source(iptv::SourceKind kind)
{
    if (!require_parent() || iptv_ime_busy())
        return;
    if (refreshing())
    {
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then edit the source."));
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
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then edit the source."));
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
        model.notify(Level::error, tr("That TV server address cannot be used"),
                     tr("Enter its HTTP or HTTPS address, including its port when needed."));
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
        notify(Level::error, tr("The TV server details could not be saved"),
               tr("Check the address and account details."));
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
        std::string body;
        if (const auto *other = duplicate ? saved_source(duplicate) : nullptr)
        {
            char text[512];
            std::snprintf(text, sizeof(text), tr("This account is already saved as %s."),
                          other->name.c_str());
            body = text;
        }
        notify(Level::error, tr("The source could not be saved"), std::move(body));
        return false;
    }
    reload_sources();
    // Editing the selected source must discard the old source's in-memory catalog.
    if (source.id == selected_source_id_)
    {
        // The stored record, never the caller's copy, carries the address and identity.
        const auto *stored = saved_source(source.id);
        select_source_record(stored ? SavedSource(*stored) : source);
        load_cache();
    }
    if (activate || source.id == selected_source_id_)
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
        model.notify(Level::error, tr("That portal address cannot be used"),
                     tr("Enter the provider's HTTP or HTTPS portal address."));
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
        model.notify(Level::error, tr("That MAC code cannot be used"),
                     tr("Use the six pairs supplied by the provider, such as 00:1A:79:12:34:56."));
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
void Model::remove_cache_files(const std::string &cache) const
{
    std::vector<std::string> files;
    for (const char *suffix : {"", "-journal", "-wal", "-shm", ".bak", ".bak-journal", ".new"})
        files.push_back(cache + suffix);
    const auto slash = cache.find_last_of('/');
    const auto folder = cache.substr(0, slash), prefix = cache.substr(slash + 1) + ".";
    if (DIR *entries = opendir(folder.c_str()))
    {
        while (const auto *entry = readdir(entries))
            if (std::string_view(entry->d_name).starts_with(prefix))
                files.push_back(folder + "/" + entry->d_name);
        closedir(entries);
    }
    else // no listing: the names known without one, so all but single shows' episodes
        for (const auto &list :
             {vod_cache_file(cache, VodKind::movies), vod_cache_file(cache, VodKind::series),
              cache + ".guide.sqlite3", cache + ".checks.sqlite3"})
            for (const char *suffix : {"", "-journal", ".bak", ".bak-journal", ".new"})
                files.push_back(list + suffix);
    for (const auto &file : files)
        (void)std::remove(file.c_str());
}

bool Model::remove_source(std::int64_t id)
{
    if (!require_parent())
        return false;
    if (refresh_running())
    {
        notify(Level::warning, tr("An update is running"),
               tr("Wait for it to finish, then choose a source."));
        return false;
    }
    const auto *source = saved_source(id);
    if (source == nullptr || id <= 1 || source->kind == 0 || source->url.empty())
        return false;
    // Waits for the files alone: a download let go before its save never touches them, and a
    // save past stopping is ended, or it would bring them back.
    if (id == selected_source_id_)
    {
        drop_queued_refresh();
        release_workers();
    }
    else
        stop_discovery();
    const auto files = id > 3    ? source_cache_path(id)
                       : id == 2 ? cache_dir_ + "/prosperotv-custom-catalog.sqlite3"
                                 : cache_dir_ + "/prosperotv-xtream-catalog.sqlite3";
    {
        const diag::Section timed("frame: wait for a removed source's files");
        const jobs::KnownStall known("remove_source files");
        interrupt_files(files);
        cache_gate_.wait_until_free(files);
    }
    if (id >= 2 && id <= 4)
    {
        auto empty = original_source(id);
        if (!library_.save_source(&empty))
            return false;
        // The slot stays, so its history goes here; the delete trigger covers other ids.
        (void)library_.clear_channel_history(id);
        if (id == 2)
            (void)std::remove(path("iptv-custom-source-v1.txt").c_str());
        else if (id == 3)
            (void)std::remove(path("prosperotv-xtream-v1.txt").c_str());
    }
    else
    {
        if (!library_.remove_source(id))
            return false;
        remove_cache_files(files); // an original slot's stay, as the slot does
        std::erase_if(interrupted_saves_,
                      [&](const auto &list) { return list.first.starts_with(files); });
    }
    reload_sources();
    if (selected_source_id_ == id)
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
        use_saved_source(1);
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
        vod_.configure(active_source_ == iptv::SourceKind::Xtream ? xtream_
                                                                  : iptv::XtreamCredentials{},
                       cache_path(active_source_), schedule_, next.user_agent, next.referrer,
                       next.extra_headers,
                       active_source_ == iptv::SourceKind::Xtream ? source_id(active_source_) : 0,
                       id);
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
        notify(Level::warning, tr("Continue watching could not be saved"), "");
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
        notify(Level::error, tr("Playback position could not be saved"), "");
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
    notify(Level::ready, tr("Sleep timer finished"), tr("Choose a channel to watch again."));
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
    if (!has_catalog())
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
    if (!library_.hide_category(source_id(active_source_), category, hidden))
        return false;
    hidden_categories_ = library_.hidden_categories(source_id(active_source_));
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
bool Model::import_usb_playlist(const std::string &file)
{
    if (!require_parent() || refreshing() || !usb_playlist_path(file))
        return false;
    const auto available = [this]
    {
        const jobs::KnownStall known("usb_playlists import");
        return usb_playlists(usb_root_);
    }();
    if (std::find(available.begin(), available.end(), file) == available.end())
    {
        notify(Level::error, tr("The USB playlist is no longer available"));
        return false;
    }
    for (const auto &source : sources_)
        if (source.kind == 1 && source.url == file)
        {
            use_saved_source(source.id);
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
