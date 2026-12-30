// ProsperoTV - Saved playlists and accounts, with independent refresh schedules.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/sources_screen.hpp"
#include "tv/draw.hpp"
#include "tv/stream_sniff.hpp"
#include "tv/platform.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace ptv
{
namespace
{
constexpr Rect kList{kMargin, 250, 1010, 670};
constexpr Rect kPanel{1144, 250, kWidth - kMargin - 1144, 640};
// The source menu: rows anchored to the bottom of the panel.
constexpr float kMenuRow = 44.0f;
// Menu rows on screen at once; the rest scroll into view.
constexpr std::size_t kMenuShown = 7;
constexpr std::int64_t kSourceCheckRow = -7;
// Compatibility strings, not a claim that this app runs either client.
constexpr const char *kUserAgents[] = {"", "", "IPTVSmartersPro", "VLC/3.0.21 LibVLC/3.0.21"};

std::string account_date(std::int64_t stamp)
{
    if (stamp < 0)
        return tr("Not supplied");
    if (stamp == 0)
        return tr("No expiry reported");
    char text[32]{};
    std::tm utc{};
    if (platform::calendar_time(stamp, false, utc) &&
        std::strftime(text, sizeof(text), "%Y-%m-%d UTC", &utc))
        return text;
    return tr("Not supplied");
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

// "5 min ago" from a time in seconds since 1970.
std::string ago(std::int64_t stamp, std::int64_t now)
{
    const auto seconds = std::max<std::int64_t>(0, now - stamp);
    char text[96]{};
    if (seconds < 60)
        return tr("Just now");
    if (seconds < 3600)
        std::snprintf(text, sizeof(text), tr("%d min ago"), static_cast<int>(seconds / 60));
    else if (seconds < 2 * 86400)
        std::snprintf(text, sizeof(text), tr("%d h ago"), static_cast<int>(seconds / 3600));
    else
        std::snprintf(text, sizeof(text), tr("%d days ago"), static_cast<int>(seconds / 86400));
    return text;
}

// "10:42" today, "yesterday", else the date. Until 3a's locale helpers: ISO dates.
std::string updated_when(std::int64_t stamp, std::int64_t now, bool *yesterday)
{
    *yesterday = false;
    std::tm then{}, today{}, before{};
    char text[32]{};
    if (stamp <= 0 || !platform::calendar_time(static_cast<std::uint64_t>(stamp), true, then) ||
        !platform::calendar_time(static_cast<std::uint64_t>(std::max<std::int64_t>(now, 0)), true,
                                 today))
        return {};
    const auto same = [&](const std::tm &day)
    { return day.tm_year == then.tm_year && day.tm_yday == then.tm_yday; };
    if (same(today))
        std::strftime(text, sizeof(text), "%H:%M", &then);
    else if (now >= 86400 &&
             platform::calendar_time(static_cast<std::uint64_t>(now - 86400), true, before) &&
             same(before))
        *yesterday = true;
    else
        std::strftime(text, sizeof(text), "%Y-%m-%d", &then);
    return text;
}

// A source's state line, in the glossary's words; empty when nothing is known yet.
std::string state_line(const Model &model, const SavedSource &source, std::int64_t now)
{
    const auto prefs = model.source_prefs(source.id);
    if (!prefs.enabled)
        return tr_in("source state|Off");
    if (model.list_coming() && model.chosen_source_id() == source.id)
        return tr("Loading the saved list…");
    if (model.health(source.id) == SourceHealth::refreshing)
        return tr("Refreshing");
    const auto list = model.source_list_unix(source.id);
    bool yesterday = false;
    const auto when = updated_when(list, now, &yesterday);
    char text[256]{};
    switch (prefs.outcome)
    {
    case SourceOutcome::none:
    case SourceOutcome::ok:
        if (yesterday)
            return tr("Ready · Updated yesterday");
        if (!when.empty())
        {
            std::snprintf(text, sizeof(text), tr("Ready · Updated %s"), when.c_str());
            return text;
        }
        return tr("Not refreshed yet");
    case SourceOutcome::failed:
    case SourceOutcome::sign_in:
    case SourceOutcome::offline:
        break;
    }
    const bool sign_in = prefs.outcome == SourceOutcome::sign_in,
               offline = prefs.outcome == SourceOutcome::offline;
    if (list <= 0)
        return tr(sign_in ? "Couldn't sign in" : offline ? "No internet" : "Couldn't refresh");
    char date[32]{};
    std::tm day{};
    if (platform::calendar_time(static_cast<std::uint64_t>(list), true, day))
        std::strftime(date, sizeof(date), "%Y-%m-%d", &day);
    std::snprintf(text, sizeof(text),
                  tr(sign_in   ? "Couldn't sign in · List from %s"
                     : offline ? "No internet · List from %s"
                               : "Couldn't refresh · List from %s"),
                  date);
    return text;
}

// An address's last failure, as the failover code words it, in the interface language.
std::string host_error(const std::string &error)
{
    for (const char *pattern : {"server error %d", "not found (%d)", "Refused (%d)",
                                "connection failed (%d)", "failed (%d)"})
    {
        int number = 0;
        char check[96]{}, text[96]{};
        if (std::sscanf(error.c_str(), pattern, &number) != 1)
            continue;
        std::snprintf(check, sizeof(check), pattern, number);
        if (error != check)
            continue;
        std::snprintf(text, sizeof(text), tr(pattern), number);
        return text;
    }
    return tr(error.c_str());
}

std::string host_status(const SourceHost &host, std::int64_t now)
{
    if (!host.enabled)
        return tr((host.flags & kHostCredentialsChanged) ? "Off: user name or password changed"
                                                          : "Off");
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
        text += (text.empty() ? "" : " \xc2\xb7 ") + host_error(host.last_error);
    return text;
}

// One row of a menu: label, right-aligned value, and whether it can be chosen now.
struct MenuRow
{
    std::string label, value;
    bool available = true;
};

// A menu's rows from `top` down, `first` the first shown; -1 focuses none. Marks show the rows
// out of view.
void draw_menu(ui::Canvas &canvas, const ui::Theme &theme, float left, float width, float top,
               const std::vector<MenuRow> &rows, int focused, std::size_t first = 0,
               std::size_t shown = SIZE_MAX)
{
    auto &draw = canvas.list;
    const auto &fonts = canvas.fonts;
    const std::size_t end = std::min(rows.size(), first + std::min(shown, rows.size()));
    for (std::size_t i = first; i < end; ++i)
    {
        const Rect row{left - 16.0f, top + static_cast<float>(i - first) * kMenuRow, width + 32.0f,
                       kMenuRow - 4.0f};
        const bool focus = static_cast<int>(i) == focused;
        const auto &[label, value, available] = rows[i];
        if (focus)
        {
            draw.rounded_rect(row, 10.0f, theme.surface_high);
            draw.rounded_rect({row.x + 4.0f, row.y + 9.0f, 4.0f, row.h - 18.0f}, 2.0f,
                              available ? tone::accent : theme.text_muted);
        }
        const float baseline = row.cy() + 8.0f;
        float room = width;
        const auto dim = theme.text_muted.with_alpha(theme.text_muted.a * 0.6f);
        if (!value.empty())
            room -= ui::text(draw, fonts.regular, fonts.regular.font->fit(value, 22, width * 0.6f),
                             left + width, baseline, 22, available ? theme.text_muted : dim,
                             gfx::Align::right) +
                    16.0f;
        const auto &face = focus ? fonts.semibold : fonts.regular;
        ui::text(draw, face, face.font->fit(label, 24, std::max(room, 40.0f)), left, baseline, 24,
                 !available ? dim
                 : focus    ? theme.text
                            : theme.text_muted);
    }
    // Rows above or below the window: a short bar at that edge.
    if (first > 0)
        draw.rounded_rect({left + width / 2 - 18.0f, top - 6.0f, 36.0f, 4.0f}, 2.0f,
                          theme.text_muted);
    if (end < rows.size())
        draw.rounded_rect({left + width / 2 - 18.0f,
                           top + static_cast<float>(end - first) * kMenuRow - 2.0f, 36.0f, 4.0f},
                          2.0f, theme.text_muted);
}

const char *source_title(const SavedSource &source)
{
    static constexpr const char *defaults[] = {"No source", "Custom playlist",
                                               "Xtream Codes account", "MAC-code portal"};
    if (source.id >= 1 && source.id <= 4 && source.kind == source.id - 1 &&
        source.name == defaults[source.id - 1])
        return tr(defaults[source.id - 1]);
    return source.name.c_str();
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
    std::vector<ui::ListItem> rows;
    ids_.clear();
    for (const auto &source : model.saved_sources())
    {
        // The first slot is no source at all: nothing to show or choose.
        if (source.kind == 0 || source.kind > 5)
            continue;
        ui::ListItem row;
        row.title = source_title(source);
        row.badge = source.id == model.chosen_source_id() ? tr("In use") : "";
        std::vector<std::string> status;
        if (needs_setup(&source))
            status.emplace_back(tr("Not set up"));
        else
        {
            // A failed refresh or sign-in is flagged by a dot too.
            if (const auto prefs = model.source_prefs(source.id); prefs.enabled)
            {
                if (prefs.outcome == SourceOutcome::sign_in)
                    row.swatch = shared_.theme.danger;
                else if (prefs.outcome == SourceOutcome::failed ||
                         prefs.outcome == SourceOutcome::offline)
                    row.swatch = shared_.theme.warning;
            }
            // First, so it is the last fact dropped for room.
            if (auto state =
                    state_line(model, source, static_cast<std::int64_t>(platform::unix_time()));
                !state.empty())
                status.push_back(std::move(state));
            status.push_back(tr("Refresh: ") + std::string(tr(schedule_name(source.schedule))));
        }
        if (source.kind == 2 && !needs_setup(&source))
        {
            const auto &info = source.account;
            const auto days = account_expiry_notice(info, platform::unix_time());
            // The source in use keeps its badge; the dot still flags the expiry.
            if (days)
            {
                if (row.badge.empty())
                    row.badge = days < 0 ? tr("Expired") : tr("Expires soon");
                if (days < 0 || row.swatch.a <= 0)
                    row.swatch = days < 0 ? shared_.theme.danger : shared_.theme.warning;
            }
            if (info.checked_unix)
            {
                status.push_back(tr("Expires: ") + account_date(info.expires_unix));
                status.push_back(tr("Connection limit: ") +
                                 (info.max_connections < 0 ? std::string(tr("Not supplied"))
                                  : info.max_connections == 0
                                      ? std::string(tr("No limit reported"))
                                      : std::to_string(info.max_connections)));
                status.push_back(tr("Last checked: ") + account_date(info.checked_unix));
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
    portal.subtitle = tr("Stalker / Ministra address and MAC code");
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
    ui::ListItem usb;
    usb.title = tr("Find playlists on USB");
    usb.subtitle = tr("Top-level .m3u and .m3u8 files on connected drives");
    rows.push_back(std::move(usb));
    ids_.push_back(-6);
    usb_files_ = model.usb_playlists(); // the last scan's
    for (std::size_t i = 0; i < usb_files_.size(); ++i)
    {
        ui::ListItem row;
        row.title = tr("Import ") + usb_files_[i].substr(10);
        row.subtitle = usb_files_[i];
        rows.push_back(std::move(row));
        ids_.push_back(-100 - static_cast<std::int64_t>(i));
    }
    list_.set_items(std::move(rows));
    list_.set_focus(std::clamp(focus, 0, static_cast<int>(ids_.size()) - 1), true);
    seen_revision_ = model.revision();
    seen_choice_ = {model.chosen_source_id(), model.list_coming()};
    seen_hosts_ = host_signature();
}

std::string SourcesScreen::host_signature() const
{
    const auto &model = shared_.model;
    std::string text;
    for (const auto &source : model.saved_sources())
    {
        // The state line follows health, which changes without a revision.
        text += static_cast<char>('0' + static_cast<int>(model.health(source.id)));
        if (source.kind == 2)
        {
            text += model.active_source_host(source.id) + '|';
            for (const auto &host : model.source_hosts(source.id))
                text += static_cast<char>('0' + static_cast<int>(host.health));
            text += ';';
        }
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
    rows = {Act::edit};
    // Several server addresses: Xtream accounts that are set up.
    if (source->kind == 2 && !source->url.empty())
        rows.push_back(Act::addresses);
    // On and off once set up; for the source in use the row stays, unavailable (available()).
    if (!needs_setup(source) || !shared_.model.source_prefs(id).enabled)
        rows.push_back(Act::toggle);
    // Both moves whenever there is another source; at an end one is unavailable.
    if (std::count_if(ids_.begin(), ids_.end(), [](std::int64_t row) { return row > 1; }) > 1)
        rows.insert(rows.end(), {Act::up, Act::down});
    rows.insert(rows.end(), {Act::schedule, Act::timing, Act::guide, Act::http});
    if (removable_source(source))
        rows.push_back(Act::remove);
    return rows;
}

bool SourcesScreen::available(Act act, std::int64_t id) const
{
    const auto &model = shared_.model;
    std::vector<std::int64_t> shown;
    std::copy_if(ids_.begin(), ids_.end(), std::back_inserter(shown),
                 [](std::int64_t row) { return row > 1; });
    const auto at = std::find(shown.begin(), shown.end(), id);
    switch (act)
    {
    case Act::toggle:
        return !(model.source_prefs(id).enabled &&
                 (id == model.selected_source_id() || id == model.chosen_source_id() ||
                  model.recording_from(id)));
    case Act::up:
        return at != shown.end() && at != shown.begin();
    case Act::down:
        return at != shown.end() && at + 1 != shown.end();
    default:
        return true;
    }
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
    for (const auto &[title, minutes] : {std::pair{"Guide time correction", timing.first},
                                         std::pair{"Catch-up time correction", timing.second}})
    {
        ui::ListItem row;
        row.title = tr(title);
        row.value = (minutes > 0 ? "+" : "") + std::to_string(minutes) + " min";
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
    const auto focused_act = rows[static_cast<std::size_t>(action_)];
    // These say themselves whether they worked.
    const bool on_remove = focused_act == Act::remove || focused_act == Act::toggle ||
                           focused_act == Act::up || focused_act == Act::down;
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
        // Unavailable here: nothing happens and the focus stays.
        if (!available(focused_act, menu_source_))
        {
            feedback.play(audio::Cue::error);
            return;
        }
        if (!on_remove)
            feedback.play(audio::Cue::select);
        run(focused_act, menu_source_, feedback);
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
                model.announce(Level::warning, tr("Guide timing could not be saved"),
                               tr("Wait for downloads to finish and unlock parental controls."), 4);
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
        else if (source != nullptr && !model.source_prefs(id).enabled)
        {
            if (!model.set_source_enabled(id, true))
                feedback.play(audio::Cue::error);
            sync();
        }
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
        close_menu();
        model.edit_saved_source(id);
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
                model.announce(Level::error, tr("The schedule could not be saved"), "", 3);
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
            row.disabled = i == 0 && !model.keyboard_ready();
            if (i && source->user_agent == kUserAgents[i])
                row.badge = tr("In use");
            choices.push_back(std::move(row));
        }
        user_agents_.set_items(std::move(choices));
        user_agents_.set_focus(model.keyboard_ready() ? 0 : 1, true);
        user_agents_.enter();
        return;
    }
    case Act::remove:
        remove(id, feedback);
        return;
    case Act::toggle:
    {
        const bool done = model.set_source_enabled(id, !model.source_prefs(id).enabled);
        feedback.play(done ? audio::Cue::select : audio::Cue::error);
        sync();
        return;
    }
    case Act::up:
    case Act::down:
        move(act, id, feedback);
        return;
    }
}

void SourcesScreen::move(Act act, std::int64_t id, ui::Feedback &feedback)
{
    const bool done = shared_.model.move_source(id, act == Act::up ? -1 : 1);
    feedback.play(done ? audio::Cue::select : audio::Cue::error);
    sync();
    const auto at = std::find(ids_.begin(), ids_.end(), id);
    if (at != ids_.end())
        list_.set_focus(static_cast<int>(at - ids_.begin()), false);
    // The action stays focused, unavailable once the source reaches that end.
    const auto rows = menu_rows();
    if (const auto same = std::find(rows.begin(), rows.end(), act); same != rows.end())
        action_ = static_cast<int>(same - rows.begin());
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
    std::string name = source_title(*source);
    const int row = list_.focus();
    const bool removed = model.remove_source(id);
    if (!removed && updating)
        return;
    feedback.play(removed ? audio::Cue::select : audio::Cue::error);
    model.announce(removed ? Level::ready : Level::error,
                   tr(removed ? "Source removed" : "The source could not be removed"),
                   std::move(name), 4.0f);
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
    host_action_ = 0;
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
    {
        char text[96]{};
        std::snprintf(text, sizeof(text), tr("Checking %d of %d"),
                      static_cast<int>(progress.done + 1), static_cast<int>(progress.total));
        check.subtitle = text;
    }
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
    const auto index = static_cast<std::size_t>(host - hosts_.data());
    std::vector<HostAct> rows{HostAct::edit};
    if (index > 0)
        rows.push_back(HostAct::up);
    if (index + 1 < hosts_.size())
        rows.push_back(HostAct::down);
    rows.push_back(HostAct::toggle);
    // An address that is off is never sent the account.
    if (host->enabled)
        rows.push_back(HostAct::check);
    rows.push_back(HostAct::remove);
    return rows;
}

void SourcesScreen::handle_addresses(const InputFrame &input, ui::Feedback &feedback)
{
    auto &model = shared_.model;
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
        host_action_ = 0;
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
        host_action_ = 0;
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
    host_action_ = std::clamp(host_action_, 0, count - 1);
    if (input.is_pressed(Action::back) || input.nav == Direction::left)
    {
        host_menu_ = confirm_remove_ = false;
        feedback.play(audio::Cue::back);
        return;
    }
    if (input.nav == Direction::up || input.nav == Direction::down)
    {
        const int next =
            std::clamp(host_action_ + (input.nav == Direction::up ? -1 : 1), 0, count - 1);
        if (next != host_action_)
            feedback.play(audio::Cue::focus);
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error);
        host_action_ = next;
        confirm_remove_ = false;
        return;
    }
    if (input.is_pressed(Action::confirm))
        run_host(rows[static_cast<std::size_t>(host_action_)], feedback);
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
        if (done)
            host_menu_ = false;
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
    // The menu stays on the same action where it still applies.
    const auto rows = host_rows();
    const auto at = std::find(rows.begin(), rows.end(), act);
    if (at != rows.end())
        host_action_ = static_cast<int>(at - rows.begin());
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
                ? "The provider names this server when signing in. Add it to try it when the "
                  "others do not answer."
                : "The account tries these addresses from the top and moves to the next one "
                  "when an address does not answer. Every address uses the account's user name "
                  "and password.";
        ui::paragraph(draw, fonts.regular, tr(text), left, 330, 26, width, 38, theme.text_muted,
                      10);
        return;
    }
    const auto title = redact_address(host->url);
    ui::text(draw, fonts.display, fonts.display.font->fit(title, 32, width), left, 315, 32,
             theme.text);
    std::string status = host_status(*host, static_cast<std::int64_t>(platform::unix_time()));
    if (host->url == model.active_source_host(hosts_source_))
        status = std::string(tr("In use")) + " \xc2\xb7 " + status;
    ui::paragraph(draw, fonts.regular, status, left, 365, 24, width, 32, theme.text_muted, 3);
    const auto rows = host_rows();
    const float top = kPanel.y + kPanel.h - 20.0f - static_cast<float>(rows.size()) * kMenuRow;
    ui::text(draw, fonts.semibold, tr("Address settings"), left, top - 14.0f, 20,
             host_menu_ ? theme.text : theme.text_muted);
    std::vector<MenuRow> labels;
    for (std::size_t i = 0; i < rows.size(); ++i)
        switch (rows[i])
        {
        case HostAct::edit:
            labels.push_back({tr("Edit address"), ""});
            break;
        case HostAct::up:
            labels.push_back({tr("Move up"), ""});
            break;
        case HostAct::down:
            labels.push_back({tr("Move down"), ""});
            break;
        case HostAct::toggle:
            labels.push_back({tr(host->enabled ? "Turn off" : "Turn on"), ""});
            break;
        case HostAct::check:
            labels.push_back({tr("Check now"), ""});
            break;
        case HostAct::remove:
            labels.push_back(
                {tr(confirm_remove_ && host_menu_ && static_cast<int>(i) == host_action_
                        ? "Press Cross again to remove"
                        : "Remove address"),
                 ""});
            break;
        }
    draw_menu(canvas, theme, left, width, top, labels, host_menu_ ? host_action_ : -1);
}

void SourcesScreen::update(float dt)
{
    auto &model = shared_.model;
    host_clock_ += dt;
    if (find_scan_ != 0 && model.usb_scanned(find_scan_))
    {
        find_scan_ = 0;
        sync();
        model.announce(Level::ready,
                       usb_files_.empty() ? tr("No USB playlists found")
                                          : tr("Choose a playlist below"),
                       tr("Use the root of a USB drive, with .m3u or .m3u8 files."), 4);
    }
    if (seen_revision_ != model.revision())
    {
        sync();
        if (in_addresses())
            sync_hosts();
    }
    // A choice shows at once, before its list is in.
    else if (seen_choice_ != std::pair(model.chosen_source_id(), model.list_coming()))
        sync();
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
    if (in_menu() && (focused_id() != menu_source_ || menu_rows().empty()))
        close_menu();
    model.view.focused_source = list_.focus();
    list_.set_active(!in_menu());
    list_.style.reduced_motion = shared_.settings.reduced_motion;
    list_.update(dt);
    user_agents_.style.reduced_motion = shared_.settings.reduced_motion;
    user_agents_.update(dt);
    addresses_.set_active(!host_menu_);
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
                   ? "Left/Right adjusts by 30 minutes. Cross resets to zero. Guide correction "
                     "moves programme times; catch-up correction adjusts the provider's original "
                     "archive time. XMLTV time zones and scheduled updates remain automatic."
                   : "Presets change only the user agent. Custom entry also edits other HTTP "
                     "settings."),
            kPanel.x + 36, 330, 26, kPanel.w - 72, 38, theme.text_muted, 8);
        return;
    }
    ui::text(draw, fonts.semibold, tr("WHERE THE CHANNELS COME FROM"), kMargin, 162, 18,
             tone::accent, gfx::Align::left, 4);
    ui::text(draw, fonts.display, tr("Sources"), kMargin - 3, 224, 60, theme.text);
    list_.draw(canvas);
    const auto focused = list_.row_rect(list_.focus());
    draw.push_clip(kList);
    draw.rounded_rect({focused.x + 7, focused.y + 14, 5, focused.h - 28}, 2, tone::accent);
    draw.pop_clip();
    draw_glass(canvas, theme, kPanel, 26);
    const float left = kPanel.x + 36, width = kPanel.w - 72;
    const auto id = focused_id();
    const auto *source = model.saved_source(id);
    const std::string title = id == kSourceCheckRow ? tr("Check active source")
                              : source != nullptr   ? source_title(*source)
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
    // The menu is anchored to the bottom; a detail line is drawn only above its heading.
    // At most kMenuShown rows, so the details above keep their room; the window follows focus.
    const auto rows = menu_rows();
    const std::size_t shown = std::min(rows.size(), kMenuShown);
    const std::size_t first =
        in_menu() && rows.size() > shown
            ? static_cast<std::size_t>(std::clamp(action_ - static_cast<int>(shown) / 2, 0,
                                                  static_cast<int>(rows.size() - shown)))
            : 0;
    const float top = kPanel.y + kPanel.h - 20.0f - static_cast<float>(shown) * kMenuRow;
    const float limit = rows.empty() ? kPanel.y + kPanel.h : top - 36.0f;
    const auto lines = [&](float baseline, float step, int most)
    { return std::clamp(static_cast<int>((limit - baseline) / step) + 1, 0, most); };
    ui::paragraph(draw, fonts.regular, address, left, 365, 24, width, 32, theme.text_muted,
                  lines(365, 32, live > 1 ? 1 : 2));
    if (source->kind == 2 && live > 1 && lines(399, 1, 1))
    {
        char text[160]{};
        std::snprintf(text, sizeof(text), tr("%d of %d addresses working"),
                      static_cast<int>(working), static_cast<int>(live));
        std::string line = text;
        const auto active = model.active_source_host(id);
        if (!active.empty() && active != source->url)
            line += std::string(" \xc2\xb7 ") + tr("Using a backup address");
        ui::text(draw, fonts.regular, fonts.regular.font->fit(line, 20, width), left, 399, 20,
                 theme.text_muted);
    }
    const auto guide_url = model.guide_url_override(id);
    if (!guide_url.empty() && lines(433, 1, 1))
        ui::text(draw, fonts.regular,
                 fonts.regular.font->fit(tr("XMLTV: ") + redact_address(guide_url), 20, width),
                 left, 433, 20, theme.text_muted);
    // Larger text keeps one line of detail so the menu below never overlaps it.
    const int detail_lines = shared_.settings.larger_text || shown > 6 ? 1 : 2;
    if (id == model.selected_source_id() && lines(477, 1, 1))
    {
        const auto &counts = model.counts();
        std::string line = group_digits(counts.channels) + tr(" channels");
        if (counts.movies)
            line += " \xc2\xb7 " + group_digits(*counts.movies) + tr(" movies");
        if (counts.shows)
            line += " \xc2\xb7 " + group_digits(*counts.shows) + tr(" TV shows");
        ui::text(draw, fonts.semibold, fonts.semibold.font->fit(line, 24, width), left, 477, 24,
                 theme.text);
        if (const int shown = lines(509, 30, detail_lines))
            ui::paragraph(draw, fonts.regular, model.source_detail(), left, 509, 22, width, 30,
                          theme.text_muted, shown);
    }
    else if (id != model.selected_source_id() && !needs_setup(source))
        if (const int count = lines(477, 30, detail_lines))
            ui::paragraph(draw, fonts.regular,
                          model.source_prefs(id).enabled
                              ? tr("A saved list opens immediately; a download runs only when due "
                                   "or when requested.")
                              : tr("Turned off: not searched, and it makes no network requests."),
                          left, 477, 22, width, 30, theme.text_muted, count);

    if (rows.empty())
        return;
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
    std::vector<MenuRow> labels;
    for (const auto act : rows)
    {
        auto [label, value] = menu_label(act, *source);
        labels.push_back({std::move(label), std::move(value), available(act, id)});
    }
    draw_menu(canvas, theme, left, width, top, labels, in_menu() ? action_ : -1, first, shown);
}

std::pair<std::string, std::string> SourcesScreen::menu_label(Act act,
                                                              const SavedSource &source) const
{
    switch (act)
    {
    case Act::edit:
        return {tr("Edit"), ""};
    case Act::addresses:
        return {tr("Server addresses"), ""};
    case Act::toggle:
        return {tr(shared_.model.source_prefs(source.id).enabled ? "Turn off" : "Turn on"),
                available(act, source.id)                 ? ""
                : shared_.model.recording_from(source.id) ? tr("Recording from this source")
                                                          : tr("Use another source first")};
    case Act::up:
        return {tr("Move up"), ""};
    case Act::down:
        return {tr("Move down"), ""};
    case Act::schedule:
        return {tr("Refresh schedule"), tr(schedule_name(source.schedule))};
    case Act::timing:
        return {tr("Guide timing"), ""};
    case Act::guide:
        return {tr("XMLTV guide"), ""};
    case Act::http:
        return {tr("HTTP settings"), ""};
    case Act::remove:
        return {tr("Remove source"), ""};
    }
    return {};
}

std::string SourcesScreen::menu_row() const
{
    const auto rows = menu_rows();
    const auto *source = shared_.model.saved_source(focused_id());
    if (!in_menu() || source == nullptr || action_ < 0 ||
        static_cast<std::size_t>(action_) >= rows.size())
        return {};
    return menu_label(rows[static_cast<std::size_t>(action_)], *source).first;
}

std::string SourcesScreen::row_state(std::int64_t id) const
{
    const auto *source = shared_.model.saved_source(id);
    return source ? state_line(shared_.model, *source,
                               static_cast<std::int64_t>(platform::unix_time()))
                  : std::string();
}

bool SourcesScreen::menu_row_available() const
{
    const auto rows = menu_rows();
    return in_menu() && action_ >= 0 && static_cast<std::size_t>(action_) < rows.size() &&
           available(rows[static_cast<std::size_t>(action_)], menu_source_);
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
        add({ui::Button::cross, tr("Edit")});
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
    if (id == kSourceCheckRow)
        add({ui::Button::cross, tr(shared_.model.checking_source() ? "Cancel source check"
                                                                   : "Check active source")});
    else if (id < 0)
        add({ui::Button::cross, tr("Add")});
    else if (source != nullptr && !shared_.model.source_prefs(id).enabled)
        add({ui::Button::cross, tr("Turn on")});
    else if (id != shared_.model.chosen_source_id())
        add({ui::Button::cross, needs_setup(source) ? tr("Set up") : tr("Use source")});
    if (id > 1 && source != nullptr)
        add({ui::Button::triangle, tr("Source settings")});
    return count;
}
} // namespace ptv
