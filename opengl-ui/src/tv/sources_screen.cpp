// ProsperoTV - Saved playlists and accounts, with independent refresh schedules.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/sources_screen.hpp"
#include "tv/draw.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_text.hpp"
#include "tv/source_text.hpp"
#include "tv/status_text.hpp"
#include "tv/stream_sniff.hpp"
#include "tv/platform.hpp"
#include "tv/widgets/field_message.hpp"
#include "tv/widgets/focus.hpp"

#include <algorithm>
#include <cstdio>

namespace ptv
{
namespace
{
constexpr Rect kList{kMargin, 250, 1010, 670};
constexpr Rect kPanel{1144, 250, kWidth - kMargin - 1144, 640};
// The source menu: rows anchored to the bottom of the panel.
constexpr float kMenuRow = 44.0f;
constexpr std::int64_t kSourceCheckRow = -7;
// Compatibility strings, not a claim that this app runs either client.
constexpr const char *kUserAgents[] = {"", "", "IPTVSmartersPro", "VLC/3.0.21 LibVLC/3.0.21"};

// An expiry date, or a check that may be today or yesterday.
std::string account_date(std::int64_t stamp, bool expiry)
{
    if (stamp < 0)
        return tr("Not supplied");
    if (stamp == 0)
        return tr("No expiry reported");
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    const auto text = expiry ? locale::day_month(stamp, now) : locale::when(stamp, now);
    return text.empty() ? std::string(tr("Not supplied")) : text;
}

// A source with nothing to open yet.
bool needs_setup(const SavedSource *source)
{
    return source != nullptr && source->url.empty() && source->kind != 0;
}

bool removable_source(const SavedSource *source)
{
    return source != nullptr && source->id > 1 && source->kind != 0 && !source->url.empty();
}

// What a refused press says while an update runs: the in-place notice's sentence.
std::string busy_reason(NoticeCode code)
{
    Notice notice;
    notice.level = Level::warning;
    notice.code = code;
    return notice_text(notice).body;
}

// A refresh's outcome on its source's row: no codes, the list still shown and its date.
std::string row_state_text(const Model::SourceRowState &state)
{
    using Kind = Model::SourceRowState::Kind;
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    const std::string date =
        state.list_unix ? locale::day_month(static_cast<std::int64_t>(state.list_unix), now) : "";
    switch (state.kind)
    {
    case Kind::sign_in:
        return date.empty() ? std::string(tr("Couldn't sign in"))
                            : locale::fill(tr("Couldn't sign in \xc2\xb7 List from %s"), {date});
    case Kind::refresh:
        return date.empty() ? std::string(tr("Couldn't refresh"))
                            : locale::fill(tr("Couldn't refresh \xc2\xb7 List from %s"), {date});
    case Kind::not_saved:
        return tr("List not saved \xc2\xb7 The console's storage refused it");
    case Kind::not_refreshed:
        return tr("Not refreshed yet");
    case Kind::no_channels:
        return tr("No playable channels");
    case Kind::none:
        break;
    }
    return {};
}

// "5 min ago" from a time in seconds since 1970.
std::string ago(std::int64_t stamp, std::int64_t now)
{
    const auto seconds = std::max<std::int64_t>(0, now - stamp);
    if (seconds < 60)
        return tr("Just now");
    if (seconds < 3600)
        return locale::count("%s min ago", "%s min ago", static_cast<std::uint64_t>(seconds / 60));
    if (seconds < 2 * 86400)
        return locale::count("%s h ago", "%s h ago", static_cast<std::uint64_t>(seconds / 3600));
    return locale::count("%s day ago", "%s days ago", static_cast<std::uint64_t>(seconds / 86400));
}

std::string host_status(const SourceHost &host, std::int64_t now)
{
    if (!host.enabled)
        return host.flags & kHostCredentialsChanged ? tr("Off: user name or password changed")
                                                    : tr("Off");
    std::string text;
    if (host.health == HostHealth::healthy)
        text = std::string(tr("Working")) +
               (host.last_ok ? " \xc2\xb7 " + ago(host.last_ok, now) : std::string());
    else if (host.health == HostHealth::unhealthy)
        text = std::string(tr("Not answering")) +
               (host.last_fail ? " \xc2\xb7 " + ago(host.last_fail, now) : std::string());
    else if (host.last_error.empty())
        text = tr("Not checked yet");
    if (!host.last_error.empty())
        text += (text.empty() ? "" : " \xc2\xb7 ") + host_error_text(host.last_error);
    return text;
}

// A menu's rows from `top` down: label and right-aligned value; -1 focuses none. `states`, when
// given, are the rows' enabled and busy flags.
void draw_menu(ui::Canvas &canvas, const Shared &shared, float left, float width, float top,
               const std::vector<std::pair<std::string, std::string>> &rows, int focused,
               const std::vector<widgets::Button> *states = nullptr)
{
    const ui::Theme &theme = shared.theme;
    auto &draw = canvas.list;
    const auto &fonts = canvas.fonts;
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        const Rect row{left - 16.0f, top + static_cast<float>(i) * kMenuRow, width + 32.0f,
                       kMenuRow - 4.0f};
        const bool focus = static_cast<int>(i) == focused;
        const bool enabled = !states || i >= states->size() || (*states)[i].enabled;
        const bool busy = states && i < states->size() && (*states)[i].busy;
        if (focus)
        {
            draw_focus(draw, row, 10.0f, FocusKind::stacked, shared.focus_pop.value());
            draw.rounded_rect(row, 10.0f, theme.surface_high);
            draw.rounded_rect({row.x + 4.0f, row.y + 9.0f, 4.0f, row.h - 18.0f}, 2.0f,
                              tone::accent);
        }
        const auto &[label, value] = rows[i];
        const float baseline = row.cy() + 8.0f;
        float room = width;
        // A busy row's spinner goes at the end; the value (why a row is dimmed) before it.
        float end = left + width;
        if (busy)
        {
            widgets::draw_busy(draw, end - 11.0f, row.cy(), 9.0f, tone::wait, shared.clock,
                               shared.reduce_motion);
            end -= 38.0f;
            room -= 38.0f;
        }
        if (!value.empty())
            room -= ui::text(draw, fonts.regular, value, end, baseline, 22, theme.text_muted,
                             gfx::Align::right) +
                    16.0f;
        const auto &face = focus ? fonts.semibold : fonts.regular;
        ui::text(draw, face, face.font->fit(label, 24, std::max(room, 40.0f)), left, baseline, 24,
                 !enabled ? tone::disabled_text
                 : focus  ? theme.text
                          : theme.text_muted);
    }
}

} // namespace

SourcesScreen::SourcesScreen(Shared &shared) : shared_(shared)
{
    list_.style.theme = shared.theme;
    list_.style.row_height = 110;
    list_.style.gap = 12;
    list_.style.cards = true;
    list_.style.title_size = 28;
    list_.style.entrance_step = 0;
    list_.style.highlight.kind = ui::HighlightKind::ring; // the one focus ring
    list_.set_bounds(kList);
    user_agents_.style = list_.style;
    user_agents_.set_bounds(kList);
    addresses_.style = list_.style;
    addresses_.set_bounds(kList);
    scan_usb();
    sync();
    list_.set_focus(
        std::clamp(shared.model.view.focused_source, 0, static_cast<int>(ids_.size()) - 1), true);
}

void SourcesScreen::sync()
{
    const int focus = list_.focus();
    const auto &model = shared_.model;
    const bool busy = model.refreshing();
    const bool long_refresh = refresh_stage() == widgets::LoadStage::long_wait;
    std::vector<ui::ListItem> rows;
    ids_.clear();
    for (const auto &source : model.saved_sources())
    {
        // The first slot is no source at all: nothing to show or choose.
        if (source.kind == 0 || source.kind > 5)
            continue;
        ui::ListItem row;
        row.title = source_display_name(source);
        row.badge = source.id == model.selected_source_id() ? tr("In use") : "";
        std::vector<std::string> status;
        if (needs_setup(&source))
            status.emplace_back(tr("Not set up"));
        else
            status.push_back(locale::fill(tr("Refresh: %s"), {schedule_text(source.schedule)}));
        if (source.kind == 2 && !needs_setup(&source))
        {
            const auto &info = source.account;
            const auto days = account_expiry_notice(info, platform::unix_time());
            // The source in use keeps its badge; the dot still flags the expiry.
            if (days)
            {
                if (row.badge.empty())
                    row.badge = days < 0 ? tr("Expired") : tr("Expires soon");
                row.swatch = days < 0 ? shared_.theme.danger : shared_.theme.warning;
            }
            if (info.checked_unix)
            {
                status.push_back(
                    locale::fill(tr("Expires: %s"), {account_date(info.expires_unix, true)}));
                status.push_back(locale::fill(
                    tr("Connection limit: %s"),
                    {info.max_connections < 0 ? std::string(tr("Not supplied"))
                     : info.max_connections == 0
                         ? std::string(tr("No limit reported"))
                         : locale::number(static_cast<std::uint64_t>(info.max_connections))}));
                status.push_back(
                    locale::fill(tr("Last checked: %s"), {account_date(info.checked_unix, false)}));
            }
            else
                status.emplace_back(tr("Details are checked on the next refresh."));
            // Healthy while any address answers; second, so it outlasts the account facts.
            std::size_t on = 0, down = 0;
            std::string first;
            for (const auto &host : model.source_hosts(source.id))
                if (host.enabled && !(host.flags & kHostRemoved))
                {
                    if (first.empty())
                        first = host.url;
                    ++on;
                    down += host.health == HostHealth::unhealthy;
                }
            const auto active = model.active_source_host(source.id);
            if (on && down == on)
            {
                status.insert(status.begin() + 1, tr("No address answering"));
                if (row.swatch.a <= 0)
                    row.swatch = shared_.theme.danger;
            }
            else if (!active.empty() && active != first)
                status.insert(status.begin() + 1, tr("Using a backup address"));
        }
        // What its last refresh came to, and its notes, come first; an update running says so
        // instead, and the row takes no Cross until it ends.
        for (const auto &note : shared_.messages.sources_notes(source.id))
            status.insert(status.begin(), note);
        if (const auto state = model.source_row_state(source.id);
            state.kind != Model::SourceRowState::Kind::none)
            status.insert(status.begin(), row_state_text(state));
        // The source refreshing says so, and past 10 s takes Cross as Cancel; the rest wait.
        if (busy && source.id == model.refreshing_source())
        {
            status = {tr("Refreshing")};
            if (long_refresh)
            {
                if (const auto so_far = hold_.take(model.refresh_started_ms(),
                                                   std::uint64_t{model.refresh_progress()}) /
                                        1000u * 1000u)
                    status.push_back(locale::fill(tr("%s so far"), {locale::number(so_far)}));
                row.value = tr("Cancel");
            }
            else
                row.disabled = true;
        }
        else if (busy)
            row.disabled = true;
        // Room beside the badge and dot; the least important facts, last, are dropped first.
        const auto &font = shared_.fonts.regular;
        float room = kList.w - 2 * list_.style.padding - list_.style.focus_shift - 24;
        if (font.font != nullptr && !row.badge.empty())
            room -= font.measure(row.badge, list_.style.subtitle_size * 0.9f) + 42;
        if (row.swatch.a > 0)
            room -= 34;
        for (; status.size() > 1; status.pop_back())
        {
            std::string line = status[0];
            for (std::size_t i = 1; i < status.size(); ++i)
                line += " \xc2\xb7 " + status[i];
            if (font.font == nullptr || font.measure(line, list_.style.subtitle_size) <= room)
                break;
        }
        for (std::size_t i = 0; i < status.size(); ++i)
            row.subtitle += (i ? " \xc2\xb7 " : "") + status[i];
        rows.push_back(std::move(row));
        ids_.push_back(source.id);
    }
    if (model.has_catalog())
    {
        ui::ListItem check;
        check.title = tr(model.checking_source() ? "Cancel source check" : "Check active source");
        check.subtitle = model.source_check_status();
        rows.push_back(std::move(check));
        ids_.push_back(kSourceCheckRow);
    }
    ui::ListItem playlist;
    playlist.title = tr("Add another playlist");
    playlist.subtitle = tr("M3U or M3U8 address");
    rows.push_back(std::move(playlist));
    ids_.push_back(-1);
    ui::ListItem account;
    account.title = tr("Add another Xtream account");
    account.subtitle = tr("Server, user name and password");
    rows.push_back(std::move(account));
    ids_.push_back(-2);
    ui::ListItem portal;
    portal.title = tr("Add another MAC-code portal");
    portal.subtitle = tr("Stalker or Ministra address and MAC code");
    rows.push_back(std::move(portal));
    ids_.push_back(-3);
    ui::ListItem tuner;
    tuner.title = tr("Add an HDHomeRun tuner");
    tuner.subtitle = tr("Tuner address on your home network");
    rows.push_back(std::move(tuner));
    ids_.push_back(-4);
    ui::ListItem server;
    server.title = tr("Add a Tvheadend server");
    server.subtitle = tr("HTTP address and optional account");
    rows.push_back(std::move(server));
    ids_.push_back(-5);
    // An Add row with a form left half done says so.
    for (std::size_t at = 0; at < rows.size(); ++at)
    {
        constexpr FormKind kinds[] = {FormKind::playlist, FormKind::xtream, FormKind::portal,
                                      FormKind::hdhomerun, FormKind::tvheadend};
        if (ids_[at] <= -1 && ids_[at] >= -5 &&
            model.form().draft(kinds[-ids_[at] - 1], 0) != nullptr)
            rows[at].value = tr("Draft");
        if (busy && ids_[at] <= -1 && ids_[at] >= -5)
            rows[at].disabled = true;
    }
    ui::ListItem usb;
    usb.title = tr("Find playlists on USB");
    usb.subtitle = tr("Top-level .m3u and .m3u8 files on connected drives");
    rows.push_back(std::move(usb));
    ids_.push_back(-6);
    usb_files_ = model.usb_playlists(); // the last scan's
    for (std::size_t i = 0; i < usb_files_.size(); ++i)
    {
        ui::ListItem row;
        row.title = locale::fill(tr("Import %s"), {usb_files_[i].substr(10)});
        row.subtitle = usb_files_[i];
        rows.push_back(std::move(row));
        ids_.push_back(-100 - static_cast<std::int64_t>(i));
    }
    list_.set_items(std::move(rows));
    list_.set_focus(std::clamp(focus, 0, static_cast<int>(ids_.size()) - 1), true);
    seen_revision_ = model.revision();
    seen_busy_ = busy;
    seen_long_ = long_refresh;
    seen_notes_ = shared_.messages.notes_serial();
    seen_hosts_ = host_signature();
}

std::string SourcesScreen::host_signature() const
{
    const auto &model = shared_.model;
    std::string text;
    for (const auto &source : model.saved_sources())
        if (source.kind == 2)
        {
            text += model.active_source_host(source.id) + '|';
            for (const auto &host : model.source_hosts(source.id))
                text += static_cast<char>('0' + static_cast<int>(host.health));
            text += ';';
        }
    return text;
}

std::int64_t SourcesScreen::focused_id() const
{
    const int focus = list_.focus();
    return focus >= 0 && static_cast<std::size_t>(focus) < ids_.size() ? ids_[focus] : 1;
}

std::vector<SourcesScreen::Act> SourcesScreen::menu_rows() const
{
    const auto id = focused_id();
    const auto *source = shared_.model.saved_source(id);
    std::vector<Act> rows;
    if (id <= 1 || source == nullptr)
        return rows;
    // Every saved source but the empty first slot; Remove only when set up.
    rows = {Act::edit, Act::schedule, Act::timing, Act::guide, Act::http};
    // Several server addresses: Xtream accounts that are set up.
    if (source->kind == 2 && !source->url.empty())
        rows.insert(rows.begin() + 1, Act::addresses);
    if (removable_source(source))
        rows.push_back(Act::remove);
    return rows;
}

widgets::LoadStage SourcesScreen::refresh_stage() const
{
    return widgets::LoadTimer::stage(shared_.model.refresh_started_ms(), shared_.messages.now_ms());
}

bool SourcesScreen::busy_act(Act act) const
{
    if (!shared_.model.refreshing())
        return false;
    return act == Act::edit || act == Act::guide || act == Act::http || act == Act::remove;
}

std::string SourcesScreen::refusal_reason() const
{
    if (!shared_.model.refreshing())
        return {};
    if (in_menu())
    {
        const auto rows = menu_rows();
        const auto at = static_cast<std::size_t>(std::max(action_, 0));
        if (at >= rows.size() || !busy_act(rows[at]))
            return {};
        return busy_reason(rows[at] == Act::remove ? NoticeCode::update_running_choose
                                                   : NoticeCode::update_running_edit);
    }
    const auto focus = static_cast<std::size_t>(std::max(list_.focus(), 0));
    if (focus >= list_.items().size() || !list_.items()[focus].disabled ||
        ids_[focus] == shared_.model.refreshing_source()) // its own row says Refreshing
        return {};
    return busy_reason(ids_[focus] < 0 ? NoticeCode::update_running_edit
                                       : NoticeCode::update_running_choose);
}

bool SourcesScreen::try_again(std::int64_t id) const
{
    const auto &model = shared_.model;
    return id == model.selected_source_id() && !model.refreshing() &&
           model.source_row_state(id).kind != Model::SourceRowState::Kind::none;
}

void SourcesScreen::open_menu(std::int64_t id)
{
    menu_source_ = id;
    action_ = 0;
}

void SourcesScreen::close_menu()
{
    menu_source_ = 0;
    action_ = 0;
}

void SourcesScreen::enter()
{
    http_source_ = timing_source_ = hosts_source_ = 0;
    host_menu_ = confirm_remove_ = false;
    close_menu();
    scan_usb();
    sync();
    list_.enter();
}
// The playlist rows follow once it is taken in; not while a check holds the menu's resources.
void SourcesScreen::scan_usb()
{
    if (!shared_.model.checking_source())
        (void)shared_.model.scan_usb();
}

void SourcesScreen::sync_timing()
{
    const int focus = user_agents_.focus();
    const auto timing = shared_.model.guide_timing(timing_source_);
    std::vector<ui::ListItem> rows;
    for (const auto &[title, minutes] : {std::pair{tr("Guide time correction"), timing.first},
                                         std::pair{tr("Catch-up time correction"), timing.second}})
    {
        ui::ListItem row;
        row.title = title;
        row.value =
            locale::fill(tr("%s min"), {(minutes > 0 ? "+" : "") + std::to_string(minutes)});
        rows.push_back(std::move(row));
    }
    user_agents_.set_items(std::move(rows));
    user_agents_.set_focus(std::clamp(focus, 0, 1), true);
}

void SourcesScreen::handle_menu(const InputFrame &input, ui::Feedback &feedback)
{
    const auto rows = menu_rows();
    const int count = static_cast<int>(rows.size());
    if (count == 0)
    {
        close_menu();
        return;
    }
    action_ = std::clamp(action_, 0, count - 1);
    const bool on_remove = rows[static_cast<std::size_t>(action_)] == Act::remove;
    if (input.is_pressed(Action::back) || input.nav == Direction::left)
    {
        close_menu();
        feedback.play(audio::Cue::back);
        return;
    }
    if (input.nav == Direction::up || input.nav == Direction::down)
    {
        const int next = std::clamp(action_ + (input.nav == Direction::up ? -1 : 1), 0, count - 1);
        if (next != action_)
            feedback.play(audio::Cue::focus);
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error);
        action_ = next;
        return;
    }
    if (input.is_pressed(Action::confirm))
    {
        // Refused while an update runs; the panel says why.
        if (busy_act(rows[static_cast<std::size_t>(action_)]))
        {
            feedback.play(audio::Cue::error);
            return;
        }
        if (!on_remove)
            feedback.play(audio::Cue::select);
        run(rows[static_cast<std::size_t>(action_)], menu_source_, feedback);
    }
}

void SourcesScreen::handle(const InputFrame &input, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    if (in_menu())
    {
        handle_menu(input, feedback);
        return;
    }
    if (in_addresses())
    {
        handle_addresses(input, feedback);
        return;
    }
    if (timing_source_)
    {
        if (input.is_pressed(Action::back))
        {
            timing_source_ = 0;
            feedback.play(audio::Cue::back);
            return;
        }
        if (input.nav == Direction::left || input.nav == Direction::right ||
            input.is_pressed(Action::confirm))
        {
            auto timing = model.guide_timing(timing_source_);
            auto &value = user_agents_.focus() == 0 ? timing.first : timing.second;
            value = input.is_pressed(Action::confirm)
                        ? 0
                        : std::clamp(value + (input.nav == Direction::left ? -30 : 30), -720, 720);
            const bool ok = model.set_guide_timing(timing_source_, timing.first, timing.second);
            feedback.play(ok ? audio::Cue::select : audio::Cue::error);
            if (!ok)
                shared_.messages.block(tr("Guide timing could not be saved"),
                     tr("Wait for downloads to finish and unlock parental controls."));
            sync_timing();
        }
        else
            user_agents_.handle(input, feedback);
        return;
    }
    if (http_source_)
    {
        if (input.is_pressed(Action::back))
        {
            http_source_ = 0;
            feedback.play(audio::Cue::back);
        }
        else if (user_agents_.handle(input, feedback) == ui::Event::activated)
        {
            // A refusal says why and stays on the choices.
            const int choice = user_agents_.focus();
            const bool done =
                choice == 0 ? model.edit_source_http(http_source_)
                            : choice > 0 && choice < 4 &&
                                  model.set_source_user_agent(http_source_, kUserAgents[choice]);
            if (done)
                http_source_ = 0;
            else
                feedback.play(audio::Cue::error);
        }
        return;
    }
    const auto id = focused_id();
    const auto *source = id > 1 ? model.saved_source(id) : nullptr;
    if (input.is_pressed(Action::north) && source != nullptr)
    {
        open_menu(id);
        feedback.play(audio::Cue::open);
        return;
    }
    if (list_.handle(input, feedback) == ui::Event::activated)
    {
        if (id == kSourceCheckRow)
        {
            shared_.preview.clear();
            model.toggle_source_check();
        }
        else if (id == -6)
        {
            find_scan_ = model.scan_usb(); // said once it is taken in (update)
        }
        else if (id <= -100)
        {
            const auto index = static_cast<std::size_t>(-100 - id);
            if (index < usb_files_.size())
                model.import_usb_playlist(usb_files_[index]);
        }
        else if (id < 0)
            model.add_source(static_cast<iptv::SourceKind>(-id));
        else if (id == model.refreshing_source() &&
                 refresh_stage() == widgets::LoadStage::long_wait)
            model.cancel_refresh();
        else if (try_again(id))
            model.refresh(true);
        else
            model.use_saved_source(id);
    }
}

// Flows drawn on the screen or in the keyboard close the menu; back from them is the list.
void SourcesScreen::run(Act act, std::int64_t id, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    switch (act)
    {
    case Act::edit:
        if (!model.source_form_allowed())
        {
            feedback.play(audio::Cue::error);
            return;
        }
        model.edit_saved_source(id); // the menu stays: Back from the form comes back to Edit
        return;
    case Act::addresses:
        open_addresses(id);
        return;
    case Act::schedule:
        if (const auto *source = model.saved_source(id))
        {
            const auto next =
                static_cast<RefreshSchedule>((static_cast<int>(source->schedule) + 1) % 3);
            if (!model.set_schedule(id, next))
                shared_.messages.block(
                    tr("The schedule could not be saved"),
                    tr("Wait for downloads to finish and unlock parental controls."));
            sync();
        }
        return;
    case Act::timing:
        if (!model.require_parent())
            return;
        close_menu();
        timing_source_ = id;
        user_agents_.set_focus(0, true);
        sync_timing();
        user_agents_.enter();
        return;
    case Act::guide:
        if (!model.source_form_allowed())
        {
            feedback.play(audio::Cue::error);
            return;
        }
        close_menu();
        model.edit_guide_url(id);
        return;
    case Act::http:
    {
        const auto *source = model.saved_source(id);
        if (!source || source->kind == 0)
            return;
        if (!model.source_change_allowed())
        {
            feedback.play(audio::Cue::error);
            return;
        }
        close_menu();
        http_source_ = id;
        std::vector<ui::ListItem> choices;
        const char *titles[] = {tr("Custom user agent"), tr("Default user agent"),
                                "IPTVSmartersPro", "VLC"};
        for (unsigned i = 0; i < 4; ++i)
        {
            ui::ListItem row;
            row.title = titles[i];
            row.subtitle = i > 1 ? kUserAgents[i] : i == 1 ? tr("Leave empty for the default") : "";
            // Too long for the keyboard: the row says where it is edited, and takes no Cross.
            const bool phone = i == 0 && model.http_needs_phone(id);
            if (phone)
                row.subtitle = tr("Edit long HTTP settings from the paired phone");
            row.disabled = i == 0 && (!model.keyboard_ready() || phone);
            if (i && source->user_agent == kUserAgents[i])
                row.badge = tr("In use");
            choices.push_back(std::move(row));
        }
        user_agents_.set_items(std::move(choices));
        user_agents_.set_focus(model.keyboard_ready() && !model.http_needs_phone(id) ? 0 : 1,
                               true);
        user_agents_.enter();
        return;
    }
    case Act::remove:
    {
        // A decision: asked, with Cancel where the focus opens; the answer comes to remove().
        const auto *source = shared_.model.saved_source(id);
        if (!removable_source(source) || !shared_.model.require_parent())
            return;
        widgets::DialogView ask = widgets::decision(
            locale::fill(tr("Remove %s?"), {source_display_name(*source)}),
            tr("Its lists and watch history are deleted from this console."),
            {tr("Remove"), widgets::Verb::remove, true});
        ask.target = id;
        shared_.messages.block(std::move(ask));
        return;
    }
    }
}

void SourcesScreen::remove(std::int64_t id, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    const auto *source = model.saved_source(id);
    if (!removable_source(source))
        return;
    // A locked parental control says so once, as the other actions do.
    if (!model.require_parent())
        return;
    const bool updating = model.refreshing(); // remove_source says so itself
    std::string name = source_display_name(*source);
    const int row = list_.focus();
    const bool removed = model.remove_source(id);
    if (!removed && updating)
        return;
    feedback.play(removed ? audio::Cue::select : audio::Cue::error);
    if (removed)
        shared_.messages.confirm(ToastCode::source_removed, std::move(name));
    else
        shared_.messages.block(tr("The source could not be removed"),
                               tr("The console's storage refused the change."));
    if (!removed)
        return;
    close_menu();
    sync();
    // The next source takes the row, else the one before it.
    int focus = std::clamp(row, 0, static_cast<int>(ids_.size()) - 1);
    if (focus > 0 && ids_[static_cast<std::size_t>(focus)] <= 0 &&
        ids_[static_cast<std::size_t>(focus - 1)] > 0)
        --focus;
    list_.set_focus(focus, true);
}

// ---- server addresses ----

void SourcesScreen::open_addresses(std::int64_t id)
{
    if (!shared_.model.require_parent())
        return;
    close_menu();
    hosts_source_ = id;
    host_menu_ = confirm_remove_ = false;
    addresses_.set_focus(0, true);
    sync_hosts();
    addresses_.enter();
}

void SourcesScreen::sync_hosts()
{
    const auto &model = shared_.model;
    const int focus = addresses_.focus();
    hosts_.clear();
    for (const auto &host : model.source_hosts(hosts_source_))
        if (!(host.flags & kHostRemoved))
            hosts_.push_back(host);
    suggestion_ = model.suggested_host(hosts_source_);
    const auto active = model.active_source_host(hosts_source_);
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    std::vector<ui::ListItem> rows;
    for (const auto &host : hosts_)
    {
        ui::ListItem row;
        row.title = redact_address(host.url);
        row.subtitle = host_status(host, now);
        row.badge = host.url == active ? tr("In use") : "";
        if (host.enabled && host.health != HostHealth::unknown)
            row.swatch = host.health == HostHealth::healthy ? shared_.theme.success
                                                            : shared_.theme.danger;
        rows.push_back(std::move(row));
    }
    ui::ListItem add;
    add.title = tr("Add address");
    add.subtitle = tr("Uses the account's user name and password");
    add.disabled = !model.keyboard_ready();
    if (model.form().draft(FormKind::server_address, hosts_source_))
        add.value = tr("Draft");
    rows.push_back(std::move(add));
    if (!suggestion_.empty())
    {
        ui::ListItem hint;
        hint.title = redact_address(suggestion_);
        hint.subtitle = tr("Suggested by the provider");
        rows.push_back(std::move(hint));
    }
    ui::ListItem check;
    check.title = tr("Check all addresses");
    const auto progress = model.source_hosts_check(hosts_source_);
    if (progress.total && progress.running)
        check.subtitle = locale::fill(tr("Checking %d of %d"), {locale::number(progress.done + 1),
                                                                locale::number(progress.total)});
    else
        check.subtitle =
            tr(progress.total ? "Waiting for other downloads" : "Signs in once on each address");
    rows.push_back(std::move(check));
    // Same rows: update in place, since set_items snaps the scroll and cuts a move short.
    if (rows.size() == addresses_.items().size())
        for (std::size_t i = 0; i < rows.size(); ++i)
            addresses_.item(static_cast<int>(i)) = std::move(rows[i]);
    else
    {
        addresses_.set_items(std::move(rows));
        addresses_.set_focus(
            std::clamp(focus, 0, static_cast<int>(addresses_.items().size()) - 1), true);
    }
    if (!focused_host())
        host_menu_ = confirm_remove_ = false;
    host_clock_ = 0.0f;
}

const SourceHost *SourcesScreen::focused_host() const
{
    const int focus = addresses_.focus();
    return focus >= 0 && static_cast<std::size_t>(focus) < hosts_.size()
               ? &hosts_[static_cast<std::size_t>(focus)]
               : nullptr;
}

std::vector<SourcesScreen::HostAct> SourcesScreen::host_rows() const
{
    const auto *host = focused_host();
    if (!host)
        return {};
    // Fixed rows: what does not apply is disabled (sync_host_buttons), never taken away.
    return {HostAct::edit,   HostAct::up,    HostAct::down,
            HostAct::toggle, HostAct::check, HostAct::remove};
}

std::array<unsigned, 6> SourcesScreen::host_buttons_key() const
{
    const auto *host = focused_host();
    const auto progress = shared_.model.source_hosts_check(hosts_source_);
    return {host ? static_cast<unsigned>(host - hosts_.data()) + 1u : 0u,
            static_cast<unsigned>(hosts_.size()),
            host && host->enabled,
            progress.running,
            progress.done,
            progress.total};
}

void SourcesScreen::sync_host_buttons()
{
    host_buttons_seen_ = host_buttons_key();
    const auto rows = host_rows();
    const auto *host = focused_host();
    host_buttons_.buttons.resize(rows.size());
    const auto progress = shared_.model.source_hosts_check(hosts_source_);
    for (std::size_t i = 0; i < rows.size() && host; ++i)
    {
        const auto index = static_cast<std::size_t>(host - hosts_.data());
        auto &button = host_buttons_.buttons[i];
        button.busy = false;
        switch (rows[i])
        {
        case HostAct::up:
            button.enabled = index > 0;
            break;
        case HostAct::down:
            button.enabled = index + 1 < hosts_.size();
            break;
        case HostAct::check:
            // An address that is off is never sent the account. A check ends later: busy.
            button.enabled = host->enabled;
            button.busy = host->enabled && (progress.running || progress.done < progress.total);
            break;
        default:
            button.enabled = true;
            break;
        }
    }
    host_buttons_.settle();
}

void SourcesScreen::handle_addresses(const InputFrame &input, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    // An address's message goes once the viewer moves on or acts again.
    if (input.pressed != 0 || input.nav != Direction::none)
        shared_.messages.set_field(FieldId::source_host, std::nullopt);
    if (host_menu_)
    {
        handle_host_menu(input, feedback);
        return;
    }
    if (input.is_pressed(Action::back))
    {
        hosts_source_ = 0;
        feedback.play(audio::Cue::back);
        return;
    }
    // Triangle opens an address's menu, as it opens a source's.
    if (input.is_pressed(Action::north) && focused_host())
    {
        host_menu_ = true;
        sync_host_buttons();
        host_buttons_.set_focus(0);
        confirm_remove_ = false;
        feedback.play(audio::Cue::open);
        return;
    }
    if (addresses_.handle(input, feedback) != ui::Event::activated)
        return;
    const auto focus = static_cast<std::size_t>(addresses_.focus());
    if (focused_host())
    {
        host_menu_ = true;
        sync_host_buttons();
        host_buttons_.set_focus(0);
        confirm_remove_ = false;
        return;
    }
    bool done = false;
    if (focus == hosts_.size())
        done = model.prompt_source_host(hosts_source_, {});
    else if (!suggestion_.empty() && focus == hosts_.size() + 1)
        done = model.add_source_host(hosts_source_, suggestion_);
    else
        done = model.check_source_hosts(hosts_source_);
    if (!done)
        feedback.play(audio::Cue::error);
    sync_hosts();
}

void SourcesScreen::handle_host_menu(const InputFrame &input, ui::Feedback &feedback)
{
    const auto rows = host_rows();
    const int count = static_cast<int>(rows.size());
    if (count == 0)
    {
        host_menu_ = confirm_remove_ = false;
        return;
    }
    sync_host_buttons();
    if (input.is_pressed(Action::back) || input.nav == Direction::left)
    {
        host_menu_ = confirm_remove_ = false;
        feedback.play(audio::Cue::back);
        return;
    }
    if (input.nav == Direction::up || input.nav == Direction::down)
    {
        if (host_buttons_.move(input.nav == Direction::up ? -1 : 1))
            feedback.play(audio::Cue::focus);
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error);
        confirm_remove_ = false;
        return;
    }
    if (input.is_pressed(Action::confirm))
    {
        // A row that disabled itself, or is busy, takes no second press.
        const int pressed = host_buttons_.press();
        if (pressed < 0)
            feedback.play(audio::Cue::error);
        else
            run_host(rows[static_cast<std::size_t>(pressed)], feedback);
        // In the same input event: the rule sees the press that disabled it.
        sync_host_buttons();
    }
}

void SourcesScreen::run_host(HostAct act, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    const auto *host = focused_host();
    if (!host)
        return;
    const std::string url = host->url;
    const int index = addresses_.focus();
    bool done = false;
    switch (act)
    {
    case HostAct::edit:
        // The address only: the account's user name and password stay as they are.
        done = model.prompt_source_host(hosts_source_, url);
        break;
    case HostAct::up:
    case HostAct::down:
        done = model.move_source_host(hosts_source_, url, act == HostAct::up ? -1 : 1);
        if (done)
            addresses_.set_focus(index + (act == HostAct::up ? -1 : 1), false);
        break;
    case HostAct::toggle:
        done = model.set_source_host_enabled(hosts_source_, url, !host->enabled);
        break;
    case HostAct::check:
        done = model.check_source_hosts(hosts_source_, url);
        break;
    case HostAct::remove:
    {
        // The second Cross removes; the last address turned on is refused with the reason.
        const bool last = host->enabled &&
                          std::count_if(hosts_.begin(), hosts_.end(), [](const SourceHost &other)
                                        { return other.enabled; }) == 1;
        if (!confirm_remove_ && !last)
        {
            confirm_remove_ = true;
            feedback.play(audio::Cue::focus);
            return;
        }
        confirm_remove_ = false;
        done = model.remove_source_host(hosts_source_, url);
        if (done)
            host_menu_ = false;
        break;
    }
    }
    feedback.play(done ? audio::Cue::select : audio::Cue::error);
    sync_hosts();
}

void SourcesScreen::draw_addresses(ui::Canvas &canvas) const
{
    const auto &model = shared_.model;
    const auto &theme = shared_.theme;
    auto &draw = canvas.list;
    const auto &fonts = canvas.fonts;
    ui::text(draw, fonts.display, tr("Server addresses"), kMargin, 224, 60, theme.text);
    addresses_.draw(canvas);
    const auto focus = addresses_.row_rect(addresses_.focus());
    draw.push_clip(kList);
    draw.rounded_rect({focus.x + 7, focus.y + 14, 5, focus.h - 28}, 2, tone::accent);
    draw.pop_clip();
    draw_glass(canvas, theme, kPanel, 26);
    const float left = kPanel.x + 36, width = kPanel.w - 72;
    const auto *host = focused_host();
    const auto row = static_cast<std::size_t>(addresses_.focus());
    if (!host)
    {
        const char *text =
            !suggestion_.empty() && row == hosts_.size() + 1
                ? tr("The provider names this server when signing in. Add it to try it when the "
                     "others do not answer.")
                : tr("The account tries these addresses from the top and moves to the next one "
                     "when an address does not answer. Every address uses the account's user name "
                     "and password.");
        ui::paragraph(draw, fonts.regular, text, left, 330, 26, width, 38, theme.text_muted, 10);
        return;
    }
    const auto title = redact_address(host->url);
    ui::text(draw, fonts.display, fonts.display.font->fit(title, 32, width), left, 315, 32,
             theme.text);
    std::string status = host_status(*host, static_cast<std::int64_t>(platform::unix_time()));
    if (host->url == model.active_source_host(hosts_source_))
        status = std::string(tr("In use")) + " \xc2\xb7 " + status;
    const float below =
        ui::paragraph(draw, fonts.regular, status, left, 365, 24, width, 32, theme.text_muted, 3);
    if (const auto message = shared_.messages.field(FieldId::source_host))
        widgets::draw_problem(draw, fonts, left, below - 10.0f, width, message->text,
                              widgets::ProblemSurface::s1);
    const auto rows = host_rows();
    const float top = kPanel.y + kPanel.h - 20.0f - static_cast<float>(rows.size()) * kMenuRow;
    ui::text(draw, fonts.semibold, tr("Address settings"), left, top - 14.0f, 20,
             host_menu_ ? theme.text : theme.text_muted);
    std::vector<std::pair<std::string, std::string>> labels;
    for (std::size_t i = 0; i < rows.size(); ++i)
        switch (rows[i])
        {
        case HostAct::edit:
            labels.emplace_back(tr("Edit address"), "");
            break;
        case HostAct::up:
            labels.emplace_back(tr("Move up"), i < host_buttons_.buttons.size() &&
                                                       !host_buttons_.buttons[i].enabled
                                                   ? tr("Already at the top")
                                                   : "");
            break;
        case HostAct::down:
            labels.emplace_back(tr("Move down"), i < host_buttons_.buttons.size() &&
                                                         !host_buttons_.buttons[i].enabled
                                                     ? tr("Already at the bottom")
                                                     : "");
            break;
        case HostAct::toggle:
            labels.emplace_back(tr(host->enabled ? "Turn off" : "Turn on"), "");
            break;
        case HostAct::check:
            labels.emplace_back(tr("Check now"), i >= host_buttons_.buttons.size() ? ""
                                                 : host_buttons_.buttons[i].busy ? tr("Checking…")
                                                 : !host_buttons_.buttons[i].enabled
                                                     ? tr("The address is off")
                                                     : "");
            break;
        case HostAct::remove:
            labels.emplace_back(
                tr(confirm_remove_ && host_menu_ && static_cast<int>(i) == host_buttons_.focus()
                       ? "Press Cross again to remove"
                       : "Remove address"),
                "");
            break;
        }
    draw_menu(canvas, shared_, left, width, top, labels, host_menu_ ? host_buttons_.focus() : -1,
              &host_buttons_.buttons);
}

void SourcesScreen::update(float dt)
{
    auto &model = shared_.model;
    host_clock_ += dt;
    if (find_scan_ != 0 && model.usb_scanned(find_scan_))
    {
        find_scan_ = 0;
        sync();
        // Found: the list shows them. None: the viewer asked and must know.
        if (usb_files_.empty())
            shared_.messages.block(tr("No USB playlists found"),
                                    tr("Use the root of a USB drive, with .m3u or .m3u8 files."));
    }
    // A form saved: its source's row has the focus, the menu it came from closed.
    if (const auto saved = model.take_form_saved(); saved && in_addresses())
    {
        host_menu_ = confirm_remove_ = false;
        sync_hosts();
    }
    else if (saved)
    {
        close_menu();
        sync();
        if (const auto row = std::ranges::find(ids_, saved); row != ids_.end())
            list_.set_focus(static_cast<int>(row - ids_.begin()), true);
    }
    if (seen_revision_ != model.revision() || seen_busy_ != model.refreshing() ||
        seen_long_ != (refresh_stage() == widgets::LoadStage::long_wait) ||
        (seen_long_ && host_clock_ >= 0.5f) || seen_notes_ != shared_.messages.notes_serial())
    {
        sync();
        if (seen_long_)
            host_clock_ = 0.0f; // the count so far, twice a second
        if (in_addresses())
            sync_hosts();
    }
    // Health and the address in use change without a revision: looked at twice a second.
    else if (host_clock_ >= 0.5f)
    {
        if (in_addresses())
            sync_hosts();
        else if (host_signature() != seen_hosts_)
            sync();
        host_clock_ = 0.0f;
    }
    if (in_addresses())
    {
        const auto *source = model.saved_source(hosts_source_);
        if (!source || source->kind != 2 || source->url.empty())
        {
            hosts_source_ = 0;
            host_menu_ = confirm_remove_ = false;
        }
    }
    // Shown with the menu closed too: the rows always say the focused address's state.
    if (in_addresses() && host_buttons_key() != host_buttons_seen_)
        sync_host_buttons(); // a check ending, another address focused, a change elsewhere
    if (in_menu() && (focused_id() != menu_source_ || menu_rows().empty()))
        close_menu();
    model.view.focused_source = list_.focus();
    list_.set_active(!in_menu() && shared_.screen_focused);
    list_.style.highlight.kind = kit_highlight(!in_menu() && shared_.screen_focused);
    list_.style.reduced_motion = shared_.settings.reduced_motion;
    list_.update(dt);
    user_agents_.style.reduced_motion = shared_.settings.reduced_motion;
    user_agents_.update(dt);
    addresses_.set_active(!host_menu_ && shared_.screen_focused);
    addresses_.style.highlight.kind = kit_highlight(!host_menu_ && shared_.screen_focused);
    user_agents_.set_active(shared_.screen_focused);
    user_agents_.style.highlight.kind = kit_highlight(shared_.screen_focused);
    addresses_.style.reduced_motion = shared_.settings.reduced_motion;
    addresses_.update(dt);
}

void SourcesScreen::draw(ui::Canvas &canvas) const
{
    const auto &model = shared_.model;
    const auto &theme = shared_.theme;
    auto &draw = canvas.list;
    const auto &fonts = canvas.fonts;
    if (hosts_source_)
    {
        draw_addresses(canvas);
        return;
    }
    if (http_source_ || timing_source_)
    {
        ui::text(draw, fonts.display, tr(timing_source_ ? "Guide timing" : "HTTP settings"),
                 kMargin, 224, 60, theme.text);
        user_agents_.draw(canvas);
        const auto focus = user_agents_.row_rect(user_agents_.focus());
        draw.push_clip(kList);
        draw.rounded_rect({focus.x + 7, focus.y + 14, 5, focus.h - 28}, 2, tone::accent);
        draw.pop_clip();
        draw_glass(canvas, theme, kPanel, 26);
        ui::paragraph(
            draw, fonts.regular,
            tr(timing_source_
                   ? "Left and Right adjust by 30 minutes. Cross resets to zero. Guide "
                     "correction moves program times; catch-up correction adjusts the provider's "
                     "original "
                     "archive time. XMLTV time zones and scheduled updates remain automatic."
                   : "Presets change only the user agent. Custom entry also edits other HTTP "
                     "settings."),
            kPanel.x + 36, 330, 26, kPanel.w - 72, 38, theme.text_muted, 8);
        return;
    }
    ui::text(draw, fonts.semibold, tr("WHERE THE CHANNELS COME FROM"), kMargin, 162, 18,
             tone::accent_text, gfx::Align::left, 4);
    const float title_width =
        ui::text(draw, fonts.display, tr("Sources"), kMargin - 3, 224, 60, theme.text);
    // What went wrong beyond one source (its settings could not be read): beside the title.
    if (const auto notes = shared_.messages.sources_notes(); !notes.empty())
    {
        const float x = kMargin + title_width + 36.0f;
        widgets::draw_problem(draw, fonts, x, 182.0f, kList.x + kList.w - x, notes.back(),
                              widgets::ProblemSurface::s1);
    }
    list_.draw(canvas);
    const auto focused = list_.row_rect(list_.focus());
    draw.push_clip(kList);
    draw.rounded_rect({focused.x + 7, focused.y + 14, 5, focused.h - 28}, 2, tone::accent);
    // Past 10 s the refreshing row carries the bar, with no end while its size is unknown.
    if (seen_long_)
        if (const auto at = std::ranges::find(ids_, model.refreshing_source()); at != ids_.end())
        {
            const auto row = list_.row_rect(static_cast<int>(at - ids_.begin()));
            widgets::draw_bar(draw, {row.x + 24, row.y + row.h - 12, row.w - 48, 4}, std::nullopt,
                              shared_.clock, shared_.settings.reduced_motion);
        }
    draw.pop_clip();
    draw_glass(canvas, theme, kPanel, 26);
    const float left = kPanel.x + 36, width = kPanel.w - 72;
    const auto id = focused_id();
    const auto *source = model.saved_source(id);
    const std::string title = id == kSourceCheckRow ? tr("Check active source")
                              : source != nullptr   ? source_display_name(*source)
                                                    : tr("Add a source");
    ui::text(draw, fonts.display, fonts.display.font->fit(title, 36, width), left, 315, 36,
             theme.text);
    if (id == kSourceCheckRow)
    {
        ui::paragraph(
            draw, fonts.regular,
            tr("Checks one visible live channel at a time. A decoded picture passes; only missing "
               "channel addresses fail. Unsupported formats and timeouts are skipped. Playback, "
               "previews, recording or source changes stop the check."),
            left, 375, 26, width, 38, theme.text_muted, 12);
        ui::paragraph(draw, fonts.regular, model.source_check_status(), left, 700, 24, width, 34,
                      theme.text, 5);
        return;
    }
    if (source == nullptr && (id == -6 || id <= -100))
    {
        ui::paragraph(draw, fonts.regular,
                      tr("Import a playlist from the root of /mnt/usb0 through /mnt/usb7. "
                         "Channels are saved in the app. Updates reread the same USB path; "
                         "keep that drive connected when refreshing. Missing drives leave the "
                         "last saved channels available. New USB sources use manual refresh."),
                      left, 375, 26, width, 38, theme.text_muted, 12);
        return;
    }
    if (source == nullptr)
    {
        ui::paragraph(
            draw, fonts.regular,
            tr("Keep several playlists and accounts. Each keeps its own saved channels and "
               "refresh schedule."),
            left, 375, 26, width, 38, theme.text_muted, 6);
        if (const auto why = refusal_reason(); !why.empty()) // a wait, not a fault: muted
            ui::paragraph(draw, fonts.regular, why, left, 560.0f, 22, width, 30,
                          theme.text_muted, 2);
        return;
    }
    const std::string address =
        source->url.empty() ? tr("Not set up") : redact_address(source->url);
    // An account with several addresses: how many answer, under its primary address.
    const auto hosts = model.source_hosts(id);
    std::size_t live = 0, working = 0;
    for (const auto &host : hosts)
        if (!(host.flags & kHostRemoved))
        {
            ++live;
            working += host.enabled && host.health == HostHealth::healthy;
        }
    ui::paragraph(draw, fonts.regular, address, left, 365, 24, width, 32, theme.text_muted,
                  live > 1 ? 1 : 2);
    if (source->kind == 2 && live > 1)
    {
        std::string line = locale::fill(tr("%d of %d addresses working"),
                                        {locale::number(working), locale::number(live)});
        const auto active = model.active_source_host(id);
        if (!active.empty() && active != source->url)
            line += std::string(" \xc2\xb7 ") + tr("Using a backup address");
        ui::text(draw, fonts.regular, fonts.regular.font->fit(line, 20, width), left, 399, 20,
                 theme.text_muted);
    }
    const auto guide_url = model.guide_url_override(id);
    if (!guide_url.empty())
        ui::text(draw, fonts.regular,
                 fonts.regular.font->fit(locale::fill(tr("XMLTV: %s"), {redact_address(guide_url)}),
                                         20, width),
                 left, 433, 20, theme.text_muted);
    // Larger text keeps one line of detail so the menu below never overlaps it.
    const int detail_lines = shared_.settings.larger_text || menu_rows().size() > 6 ? 1 : 2;
    // A press refused while an update runs: why, in the details' place.
    if (const auto why = refusal_reason(); !why.empty()) // a wait, not a fault: muted
        ui::paragraph(draw, fonts.regular, why, left, 430.0f, 22, width, 30, theme.text_muted, 2);
    else if (id == model.selected_source_id())
    {
        const auto &counts = model.counts();
        std::string line = locale::count("%s channel", "%s channels", counts.channels);
        if (counts.movies)
            line += " \xc2\xb7 " + locale::count("%s movie", "%s movies", *counts.movies);
        if (counts.shows)
            line += " \xc2\xb7 " + locale::count("%s series", "%s series", *counts.shows);
        if (model.has_catalog()) // never "0 channels" for a list never got
            ui::text(draw, fonts.semibold, fonts.semibold.font->fit(line, 24, width), left, 477,
                     24, theme.text);
        ui::paragraph(draw, fonts.regular, model.source_detail(), left, 509, 22, width, 30,
                      theme.text_muted, detail_lines);
    }
    else if (!needs_setup(source))
        ui::paragraph(draw, fonts.regular,
                      tr("A saved list opens immediately; a download runs only when due or when "
                         "requested."),
                      left, 477, 22, width, 30, theme.text_muted, detail_lines);

    // The source's menu, anchored to the bottom of the panel.
    const auto rows = menu_rows();
    if (rows.empty())
        return;
    const float top = kPanel.y + kPanel.h - 20.0f - static_cast<float>(rows.size()) * kMenuRow;
    float heading = left;
    if (!in_menu())
    {
        // Closed, the heading says Triangle opens it.
        const float glyph = ui::button_width(ui::Button::triangle, 26.0f);
        ui::draw_button(draw, fonts, ui::GlyphStyle::dark(), ui::Button::triangle, left,
                        top - 22.0f, 26.0f);
        heading += glyph + 10.0f;
    }
    ui::text(draw, fonts.semibold, tr("Source settings"), heading, top - 14.0f, 20,
             in_menu() ? theme.text : theme.text_muted);
    // Held while an update runs: greyed, and said once, on the row (why: refusal_reason).
    std::vector<widgets::Button> states;
    for (const auto act : rows)
        states.push_back({"", !busy_act(act), false});
    std::vector<std::pair<std::string, std::string>> labels;
    for (const auto act : rows)
        switch (act)
        {
        case Act::edit:
            labels.emplace_back(tr("Edit"), "");
            break;
        case Act::addresses:
            labels.emplace_back(tr("Server addresses"), "");
            break;
        case Act::schedule:
            labels.emplace_back(tr("Refresh schedule"), schedule_text(source->schedule));
            break;
        case Act::timing:
            labels.emplace_back(tr("Guide timing"), "");
            break;
        case Act::guide:
            labels.emplace_back(tr("XMLTV guide"), "");
            break;
        case Act::http:
            labels.emplace_back(tr("HTTP settings"), "");
            break;
        case Act::remove:
            labels.emplace_back(tr("Remove source"), "");
            break;
        }
    draw_menu(canvas, shared_, left, width, top, labels, in_menu() ? action_ : -1, &states);
}

int SourcesScreen::hints(ui::Hint *out, int capacity) const
{
    int count = 0;
    const auto add = [&](ui::Hint hint)
    {
        if (count < capacity)
            out[count++] = hint;
    };
    if (timing_source_)
    {
        add({ui::Button::dpad, tr("Change")});
        add({ui::Button::cross, tr("Reset")});
        add({ui::Button::circle, tr("Back")});
        return count;
    }
    if (http_source_)
    {
        // A preset applies at once; only the custom row is a form.
        add({ui::Button::cross, tr(user_agents_.focus() == 0 ? "Edit" : "Choose")});
        add({ui::Button::circle, tr("Back")});
        return count;
    }
    if (hosts_source_)
    {
        const auto focus = static_cast<std::size_t>(addresses_.focus());
        if (host_menu_ || focused_host())
            add({ui::Button::cross, tr("Select")});
        else if (focus + 1 == addresses_.items().size())
            add({ui::Button::cross, tr("Check now")});
        else
            add({ui::Button::cross, tr("Add")});
        add({ui::Button::circle, tr("Back")});
        return count;
    }
    if (in_menu())
    {
        add({ui::Button::cross, tr("Select")});
        add({ui::Button::circle, tr("Back")});
        return count;
    }
    const auto id = focused_id();
    const auto *source = shared_.model.saved_source(id);
    const auto at = static_cast<std::size_t>(std::max(list_.focus(), 0));
    const bool held = at < list_.items().size() && list_.items()[at].disabled;
    if (held && !(id == shared_.model.refreshing_source() && seen_long_))
    {
        // held while an update runs: Cross does nothing, so says nothing
    }
    else if (id == kSourceCheckRow)
        add({ui::Button::cross, tr(shared_.model.checking_source() ? "Cancel source check"
                                                                   : "Check active source")});
    else if (id < 0)
        add({ui::Button::cross, tr("Add")});
    else if (id == shared_.model.refreshing_source() && seen_long_)
        add({ui::Button::cross, tr("Cancel")});
    else if (try_again(id))
        add({ui::Button::cross, shared_.model.source_row_state(id).kind ==
                                            Model::SourceRowState::Kind::not_refreshed ||
                                        shared_.model.source_row_state(id).kind ==
                                            Model::SourceRowState::Kind::no_channels
                                    ? tr("Refresh")
                                    : tr("Try again")});
    else if (id != shared_.model.selected_source_id())
        add({ui::Button::cross, needs_setup(source) ? tr("Set up") : tr("Use source")});
    if (id > 1 && source != nullptr)
        add({ui::Button::triangle, tr("Source settings")});
    return count;
}
} // namespace ptv
