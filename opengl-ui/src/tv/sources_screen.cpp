// ProsperoTV - Saved playlists and accounts, with independent refresh schedules.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/sources_screen.hpp"
#include "tv/usb_playlist.hpp"
#include "tv/draw.hpp"
#include "tv/stream_sniff.hpp"
#include "tv/platform.hpp"

#include <algorithm>
#include <ctime>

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
        row.badge = source.id == model.selected_source_id() ? tr("In use") : "";
        std::vector<std::string> status;
        if (needs_setup(&source))
            status.emplace_back(tr("Not set up"));
        else
            status.push_back(tr("Refresh: ") + std::string(tr(schedule_name(source.schedule))));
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
    if (!model.checking_source())
        usb_files_ = usb_playlists(model.usb_root());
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
    if (removable_source(source))
        rows.push_back(Act::remove);
    return rows;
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
    http_source_ = timing_source_ = 0;
    close_menu();
    sync();
    list_.enter();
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
            usb_files_ = usb_playlists(model.usb_root());
            sync();
            model.announce(Level::ready,
                           usb_files_.empty() ? tr("No USB playlists found")
                                              : tr("Choose a playlist below"),
                           tr("Use the root of a USB drive, with .m3u or .m3u8 files."), 4);
        }
        else if (id <= -100)
        {
            const auto index = static_cast<std::size_t>(-100 - id);
            if (index < usb_files_.size())
                model.import_usb_playlist(usb_files_[index]);
        }
        else if (id < 0)
            model.add_source(static_cast<iptv::SourceKind>(-id));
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

void SourcesScreen::update(float dt)
{
    auto &model = shared_.model;
    if (seen_revision_ != model.revision())
    {
        sync();
    }
    if (in_menu() && (focused_id() != menu_source_ || menu_rows().empty()))
        close_menu();
    model.view.focused_source = list_.focus();
    list_.set_active(!in_menu());
    list_.style.reduced_motion = shared_.settings.reduced_motion;
    list_.update(dt);
    user_agents_.style.reduced_motion = shared_.settings.reduced_motion;
    user_agents_.update(dt);
}

void SourcesScreen::draw(ui::Canvas &canvas) const
{
    const auto &model = shared_.model;
    const auto &theme = shared_.theme;
    auto &draw = canvas.list;
    const auto &fonts = canvas.fonts;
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
    ui::paragraph(draw, fonts.regular, address, left, 365, 24, width, 32, theme.text_muted, 2);
    const auto guide_url = model.guide_url_override(id);
    if (!guide_url.empty())
        ui::text(draw, fonts.regular,
                 fonts.regular.font->fit(tr("XMLTV: ") + redact_address(guide_url), 20, width),
                 left, 433, 20, theme.text_muted);
    // Larger text keeps one line of detail so the menu below never overlaps it.
    const int detail_lines = shared_.settings.larger_text ? 1 : 2;
    if (id == model.selected_source_id())
    {
        const auto &counts = model.counts();
        std::string line = group_digits(counts.channels) + tr(" channels");
        if (counts.movies)
            line += " \xc2\xb7 " + group_digits(*counts.movies) + tr(" movies");
        if (counts.shows)
            line += " \xc2\xb7 " + group_digits(*counts.shows) + tr(" TV shows");
        ui::text(draw, fonts.semibold, fonts.semibold.font->fit(line, 24, width), left, 477, 24,
                 theme.text);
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
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        const Rect row{left - 16.0f, top + static_cast<float>(i) * kMenuRow, width + 32.0f,
                       kMenuRow - 4.0f};
        const bool focus = in_menu() && static_cast<int>(i) == action_;
        if (focus)
        {
            draw.rounded_rect(row, 10.0f, theme.surface_high);
            draw.rounded_rect({row.x + 4.0f, row.y + 9.0f, 4.0f, row.h - 18.0f}, 2.0f,
                              tone::accent);
        }
        const char *label = "";
        const char *value = "";
        switch (rows[i])
        {
        case Act::edit:
            label = tr("Edit");
            break;
        case Act::schedule:
            label = tr("Refresh schedule");
            value = tr(schedule_name(source->schedule));
            break;
        case Act::timing:
            label = tr("Guide timing");
            break;
        case Act::guide:
            label = tr("XMLTV guide");
            break;
        case Act::http:
            label = tr("HTTP settings");
            break;
        case Act::remove:
            label = tr("Remove source");
            break;
        }
        const float baseline = row.cy() + 8.0f;
        float room = width;
        if (*value != '\0')
            room -= ui::text(draw, fonts.regular, value, left + width, baseline, 22,
                             theme.text_muted, gfx::Align::right) +
                    16.0f;
        const auto &face = focus ? fonts.semibold : fonts.regular;
        ui::text(draw, face, face.font->fit(label, 24, std::max(room, 40.0f)), left, baseline, 24,
                 focus ? theme.text : theme.text_muted);
    }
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
    else if (id != shared_.model.selected_source_id())
        add({ui::Button::cross, needs_setup(source) ? tr("Set up") : tr("Use source")});
    if (id > 1 && source != nullptr)
        add({ui::Button::triangle, tr("Source settings")});
    return count;
}
} // namespace ptv
