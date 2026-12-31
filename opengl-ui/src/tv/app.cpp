// ProsperoTV - The interface: tabs, the screens, and everything that floats.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/app.hpp"

#include "tv/diag.hpp"
#include "tv/draw.hpp"
#include "tv/locale_format.hpp"
#include "tv/workers.hpp"
#include "tv/status_text.hpp"
#include "tv/title_text.hpp"
#include "tv/widgets/corner.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/toast.hpp"
#include "ui/components/overlay.hpp"
#include "qrcodegen.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ptv
{

namespace
{

// True when the cues played since `before` show the focus went somewhere: any cue, none a refusal.
bool moved(const ui::Feedback &feedback, std::size_t before)
{
    bool any = false;
    for (std::size_t i = before; i < feedback.cues.size(); ++i)
    {
        if (feedback.cues[i].cue == audio::Cue::error)
            return false;
        any = true;
    }
    return any;
}

constexpr Rect kSettingsPanel{kMargin, 250.0f, 1010.0f, 640.0f};
constexpr Rect kGlancePanel{1144.0f, 250.0f, kWidth - kMargin - 1144.0f, 640.0f};
// A film or show count, or a dash while the source has none saved.
std::string title_count(const std::optional<unsigned> &count)
{
    return count ? locale::number(*count) : std::string("—");
}
// The opening: the set stands in the middle; its moments, in seconds.
constexpr Rect kIntroSet{(kWidth - 800.0f) * 0.5f, 250.0f, 800.0f, 520.0f};
constexpr float kIntroArrive = 0.55f; // the set comes out of the dark
constexpr float kIntroLine = 0.90f;   // a line of light across its screen
constexpr float kIntroOpen = 1.30f;   // the line opens into a picture
constexpr float kIntroHold = 2.25f;   // the app's mark on the screen
constexpr float kIntroEnd = 3.20f;    // through the glass, into the app
// The tuning screen: the channel's picture in the middle, its bar below.
constexpr Rect kTuningArt{(kWidth - 640.0f) * 0.5f, 214.0f, 640.0f, 360.0f};
constexpr Rect kTuningBar{(kWidth - 560.0f) * 0.5f, 858.0f, 560.0f, 8.0f};
constexpr float kTuningStart = 0.06f;
// About: the credits at the left, how channels get here at the right.
constexpr Rect kCreditsPanel{kMargin, 250.0f, 846.0f, 690.0f};
constexpr Rect kGuidePanel{kMargin + 870.0f, 250.0f, kWidth - 2.0f * kMargin - 870.0f, 690.0f};

enum FormRow : int
{
    kRowMotion = 1,
    kRowSounds,
    kRowResolution,
    kRowChannels,
    kRowUpdate,
    kRowVolume,
    kRowAudioNormalization,
    kRowPair,
    kRowForgetPhones,
    kRowPhones,
    kRowDiagnostics,
    kRowHideFailed,
    kRowResume,
    kRowPreview,
    kRowBackup,
    kRowRestore,
    kRowReport,
    kRowProfile,
    kRowParentPin,
    kRowParentUnlock,
    kRowParentLock,
    kRowKids,
    kRowRemovePin,
    kRowParentState,
    kRowSleep,
    kRowSleepRemaining,
    kRowTheme,
    kRowLargeText,
    kRowContrast,
    kRowScreensaver,
    kRowAllowance,
    kRowBedtime,
    kRowWake,
    kRowViewingRemaining,
    kRowViewingClock,
    kRowShare,
    kRowLanguage,
    kRowAudioOutput,
    kRowStatsLine,
    kRowMovies,
    kRowShows,
};

constexpr unsigned kAllowances[] = {0, 15, 30, 60, 90, 120, 180};
std::vector<std::string> clock_choices(bool off)
{
    std::vector<std::string> choices;
    if (off)
        choices.emplace_back(tr("Off"));
    for (unsigned minute = 0; minute < 1440; minute += 30)
    {
        char text[6];
        std::snprintf(text, sizeof(text), "%02u:%02u", minute / 60, minute % 60);
        choices.emplace_back(text);
    }
    return choices;
}

constexpr const char *kTabNames[] = {"Home",    "Live TV",  "On demand", "Favorites",
                                     "Sources", "Settings", "About"};
constexpr const char *kActionNames[] = {"Up",       "Down",     "Left", "Right", "Cross", "Circle",
                                        "Triangle", "Square",   "L1",   "R1",    "L2",    "R2",
                                        "Options",  "Touchpad", "L3",   "R3"};
constexpr const char *kDirectionNames[] = {"none", "up", "down", "left", "right"};


const char *source_label(iptv::SourceKind source)
{
    switch (source)
    {
    case iptv::SourceKind::Custom:
        return tr("Your playlist");
    case iptv::SourceKind::Xtream:
        return tr("Your account");
    case iptv::SourceKind::Portal:
        return tr("Your portal");
    case iptv::SourceKind::HDHomeRun:
        return tr("Your HDHomeRun tuner");
    case iptv::SourceKind::Tvheadend:
        return tr("Your Tvheadend server");
    case iptv::SourceKind::BuiltIn:
        break;
    }
    return tr("No source");
}

} // namespace

App::App(Model &model, UiSession &session, const ui::Fonts &fonts, std::uint32_t glass_texture,
         const Settings &settings, std::string version)
    : shared_(model, session, fonts, settings), text_(model), multiview_(shared_), browse_(shared_),
      sources_(shared_), vod_(shared_), home_(shared_), search_(shared_, keyboard_),
      library_sheet_(shared_, text_), guide_sheet_(shared_), share_sheet_(shared_, text_),
      form_sheet_(shared_), update_(shared_), glass_texture_(glass_texture),
      version_(std::move(version))
{
    shared_.session.attach();
    const ui::Theme &theme = shared_.theme;

    tabs_.style.theme = theme;
    tabs_.style.kind = ui::TabKind::underline;
    tabs_.style.text_size = 26.0f;
    tabs_.style.padding = 10.0f;
    tabs_.style.gap = 14.0f;
    tabs_.style.track = false;
    tabs_.style.focus_ring = true;
    tabs_.style.on_page = true;
    tabs_.set_tabs({{tr("Home")},
                    {tr("Live TV")},
                    {tr("On demand")},
                    {tr("Favorites")},
                    {tr("Sources")},
                    {tr("Settings")},
                    {tr("About")}});
    tabs_.set_bounds({514.0f, kHeaderY - 28.0f, 1300.0f, 56.0f});
    tabs_.set_focused(false);
    tabs_.set_active(std::clamp(model.view.tab, 0, kTabCount - 1), true);
    tabs_.update(1.0f); // the kit starts its ring shown and fades it: settle it hidden now

    form_.style.theme = theme;
    form_.style.on_page = false;
    form_.style.label_ratio = 0.56f;
    form_.style.control_width = 380.0f;
    form_.style.highlight.kind = ui::HighlightKind::ring; // the one focus ring
    form_.style.on_text = tr("On");
    form_.style.off_text = tr("Off");
    form_.add_header(tr("INTERFACE"));
    form_.add_toggle(kRowMotion, tr("Reduce motion"), settings.reduced_motion).description =
        tr("Screens fade instead of sliding, and the sky stands still.");
    form_.add_toggle(kRowSounds, tr("Interface sounds"), settings.sounds);
    form_.add_slider(kRowVolume, tr("Volume"), settings.volume, 0, 100, 5).unit = "%";
    form_
        .add_choice(kRowResolution, tr("Menu sharpness"), {tr("Best for this TV"), "1080p"},
                    settings.resolution)
        .description = tr("Takes effect the next time the menu opens. Video keeps its own size.");
    form_.add_header(tr("AUDIO"));
    form_
        .add_choice(kRowAudioOutput, tr("Audio output"), {tr("Stereo"), tr("5.1 surround")},
                    settings.audio_surround ? 1 : 0)
        .description =
        tr("Use with a surround-capable HDMI receiver. Applies to the next playback.");
    form_
        .add_choice(kRowAudioNormalization, tr("Normalize channel volume"),
                    {tr("Off"), tr("Standard"), tr("Louder"), tr("Speaker boost")},
                    settings.audio_normalization)
        .description =
        tr("Standard keeps the usual level. Speaker boost is for quiet monitor speakers; use Stereo.");
    form_.add_header(tr("PHONE REMOTE"));
    form_.add_action(kRowPair, tr("Pair a phone")).chevron = true;
    form_.add_value(kRowPhones, tr("Remembered phones"), "0");
    form_.add_action(kRowForgetPhones, tr("Forget paired phones"));
    form_.add_header(tr("CHANNEL LIST"));
    form_.add_value(kRowChannels, tr("Channels"), "");
    form_.add_value(kRowMovies, tr("Movies"), "");
    form_.add_value(kRowShows, tr("Series"), "");
    form_.add_action(kRowUpdate, tr("Download it again now"));
    form_.add_toggle(kRowHideFailed, tr("Hide channels that failed"), settings.hide_failed);
    form_.add_toggle(kRowResume, tr("Start on the last channel"), settings.resume_last);
    form_.add_toggle(kRowPreview, tr("Live previews"), settings.live_preview).description =
        tr("Play the focused channel in the large television after a moment.");
    model.set_hide_failed(settings.hide_failed);
    form_
        .add_choice(kRowSleep, tr("Sleep timer"),
                    {tr("Off"), tr("15 minutes"), tr("30 minutes"), tr("60 minutes"),
                     tr("90 minutes"), tr("120 minutes")},
                    static_cast<int>(model.sleep_timer.choice()))
        .description =
        tr("Stops video after this time, including channel changes. Resets when the app closes.");
    form_.add_value(kRowSleepRemaining, tr("Time remaining"), tr("Off"));
    form_.add_header(tr("TROUBLESHOOTING"));
    form_.add_toggle(kRowDiagnostics, tr("Diagnostic log"), settings.diagnostics).description =
        std::string(tr("Records playback and decoder details for a problem report.")) + " " +
        locale::isolate(diag::destination());
    form_.add_toggle(kRowStatsLine, tr("Stats line"), settings.stats_line).description =
        tr("Keeps the codec and performance line on screen during playback.");
    form_.add_action(kRowReport, tr("Export failure report to USB")).description =
        tr("Saves the most recent playback failure or crash without account details or stream "
           "addresses.");
    form_.add_header(tr("HOUSEHOLD"));
    form_.add_value(kRowProfile, tr("Console profile"), tr("Current console user"))
        .description = tr(
        "Sources, favorites, history and paired phones belong to the console user who opened the "
        "app.");
    form_.add_header(tr("PARENTAL CONTROLS"));
    form_.add_value(kRowParentState, tr("Protection"), "");
    form_.add_action(kRowParentPin, tr("Set or change parent PIN"));
    form_.add_action(kRowParentUnlock, tr("Unlock parental controls"));
    form_.add_action(kRowParentLock, tr("Lock parental controls now"));
    form_.add_action(kRowKids, tr("Toggle kids-only mode")).description =
        tr("Only Kids categories and categories you approve. Provider labels should be reviewed.");
    form_.add_action(kRowRemovePin, tr("Remove parent PIN"));
    form_
        .add_choice(kRowAllowance, tr("Daily viewing-session allowance"),
                    {tr("Off"), tr("15 minutes"), tr("30 minutes"), tr("60 minutes"),
                     tr("90 minutes"), tr("120 minutes"), tr("180 minutes")},
                    0)
        .description =
        tr("Kids mode: includes pauses, buffering and previews. Multiview counts once.");
    form_.add_choice(kRowBedtime, tr("Bedtime"), clock_choices(true), 0);
    form_.add_choice(kRowWake, tr("Wake and daily reset"), clock_choices(false), 12).description =
        tr("Console local time. Viewing is blocked from bedtime until wake time.");
    form_.add_value(kRowViewingRemaining, tr("Viewing time left"), "");
    form_.add_value(kRowViewingClock, tr("Console clock"), "");
    form_.add_header(tr("BACKUP AND RESTORE"));
    form_.add_action(kRowBackup, tr("Back up to USB"));
    form_.add_action(kRowRestore, tr("Restore from USB"));
    form_.add_action(kRowShare, tr("Share with another console"));
    form_.add_header(tr("APPEARANCE AND ACCESSIBILITY"));
    form_
        .add_choice(kRowLanguage, tr("Interface language"),
                    {tr("System language"), "English", "Español", "Français", "Deutsch", "Italiano",
                     "Português", "Nederlands", "العربية", "עברית"},
                    settings.interface_language)
        .description = tr("Restart to apply language");
    form_.add_choice(kRowTheme, tr("Theme"), {tr("Dusk"), tr("Ocean"), tr("Forest")},
                     settings.theme);
    form_.add_toggle(kRowLargeText, tr("Larger text"), settings.larger_text).description =
        tr("25% larger text. Takes effect the next time the menu opens.");
    form_.add_toggle(kRowContrast, tr("High contrast"), settings.high_contrast);
    form_
        .add_choice(kRowScreensaver, tr("Screensaver"),
                    {tr("Off"), tr("1 minute"), tr("5 minutes"), tr("10 minutes")},
                    settings.screensaver_minutes == 0    ? 0
                    : settings.screensaver_minutes == 1  ? 1
                    : settings.screensaver_minutes == 10 ? 3
                                                         : 2)
        .description =
        tr("Blacks out idle menus and paused video. Any button wakes without acting.");
    form_.set_bounds(kSettingsPanel.inset(22.0f));
    // The viewer's switch; a debug build or a scripted run keeps its own.
    diag::set_enabled(settings.diagnostics);
    form_.set_focus(0);
    form_top_ = form_.focus();
    form_.focus_row(kRowMotion);

    failure_.style.theme = theme;
    failure_.style.width = 860.0f;
    failure_.style.body_lines = 5;
    failure_.style.scrim_color = tone::night;
    storage_dialog_.style = failure_.style;
    storage_dialog_.style.body_lines = 8;
    message_dialog_.style = failure_.style;
    toast_heard_ = shared_.messages.toast_serial(); // one from before playback has been heard

    lean_.snap(tone::ember);
    lean_dark_.snap(tone::wine);
    tab_changed();
}

App::~App()
{
    text_.cancel_all();
    shared_.art.suspend();
    shared_.session.detach();
}

bool App::take_settings_changed()
{
    return std::exchange(settings_changed_, false);
}

void App::set_volume(int volume)
{
    shared_.settings.volume = std::clamp(volume, 0, 100);
    form_.set_slider(kRowVolume, static_cast<float>(shared_.settings.volume));
}

void App::set_audio_normalization(int preset)
{
    shared_.settings.audio_normalization = preset >= 0 && preset <= 3 ? preset : 1;
    form_.set_choice(kRowAudioNormalization, shared_.settings.audio_normalization);
}

void App::set_audio_surround(bool enabled)
{
    shared_.settings.audio_surround = enabled;
    form_.set_choice(kRowAudioOutput, enabled ? 1 : 0);
}

void App::set_stats_line(bool always)
{
    shared_.settings.stats_line = always;
    form_.set_toggle(kRowStatsLine, always);
}

void App::set_profile_name(std::string name)
{
    form_.set_value_text(kRowProfile, name.empty() ? tr("Current console user") : std::move(name));
}

void App::blocking_notice(std::string title, std::string body)
{
    diag::event("notice \"%s\" | %s (dialog)", title.c_str(), body.c_str());
    if (!title.empty())
        shared_.messages.block(std::move(title), std::move(body));
}

void App::phone_connected()
{
    diag::event("phone connected (pairing screen %s)", pairing_open_ ? "open" : "closed");
    if (std::exchange(pairing_open_, false))
        shared_.messages.confirm(ToastCode::phone_connected);
}

// The drives are scanned on a job; the question opens once it is taken in (step).
void App::open_storage(StorageAction action)
{
    if (action != StorageAction::report && !shared_.model.require_parent())
        return;
    storage_wanted_ = action;
    storage_closes_ = shared_.model.closes();
    storage_scan_ = shared_.model.scan_usb(usb_root_);
}

void App::storage_found(StorageAction action, ui::Feedback &feedback)
{
    usb_drives_ = shared_.model.usb_drives();
    if (usb_drives_.empty())
    {
        blocking_notice(tr("No USB drive"), tr("Connect a readable USB drive, then try again."));
        return;
    }
    storage_action_ = action;
    usb_choice_ = 0;
    storage_question(feedback);
}

void App::storage_question(ui::Feedback &feedback)
{
    const bool restore = storage_action_ == StorageAction::restore;
    const bool report = storage_action_ == StorageAction::report;
    ui::DialogContent content;
    content.title = restore  ? tr("Restore from USB?")
                    : report ? tr("Export failure report?")
                             : tr("Back up to USB?");
    content.body = locale::fill(tr("Drive: %s"), {usb_drives_[usb_choice_]}) + "\n";
    content.body +=
        restore ? tr("ProsperoTV-backup.sqlite3 will replace this profile's sources, favorites and "
                     "settings.")
        : report
            ? tr("Saves ProsperoTV-failure.txt. Account details and stream addresses are excluded.")
            : tr("Saves ProsperoTV-backup.sqlite3, replacing any previous backup on this drive. It "
                 "contains your provider passwords: keep the drive private.");
    // The verb first and Cancel last, as every dialog; what replaces a file starts on Cancel.
    content.buttons = {{restore  ? tr("Restore")
                        : report ? tr("Export")
                                 : tr("Back up"),
                        ui::ButtonKind::primary, !report}};
    if (usb_drives_.size() > 1)
        content.buttons.push_back({tr("Next drive")});
    content.buttons.push_back({tr("Cancel")});
    content.default_button = report ? 0 : static_cast<int>(content.buttons.size()) - 1;
    storage_dialog_.open(std::move(content), feedback);
}

void App::set_pairing_info(std::string url, std::string code, unsigned seconds, unsigned phones)
{
    if (pair_url_ != url)
    {
        pair_url_ = std::move(url);
        pair_qr_.clear();
        pair_qr_size_ = 0;
        uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
        uint8_t temporary[sizeof(qr)];
        if (!pair_url_.empty() &&
            qrcodegen_encodeText(pair_url_.c_str(), temporary, qr, qrcodegen_Ecc_MEDIUM, 1, 5,
                                 qrcodegen_Mask_AUTO, true))
        {
            pair_qr_size_ = qrcodegen_getSize(qr);
            for (int y = 0; y < pair_qr_size_; ++y)
                for (int x = 0; x < pair_qr_size_; ++x)
                    pair_qr_.push_back(qrcodegen_getModule(qr, x, y));
        }
    }
    pair_code_ = std::move(code);
    pair_seconds_ = seconds;
    form_.set_value_text(kRowPhones, std::to_string(phones));
    form_.set_disabled(kRowForgetPhones, phones == 0);
}

void App::draw_pairing(ui::Canvas &canvas) const
{
    auto &list = canvas.list;
    const auto &fonts = canvas.fonts;
    const auto &theme = shared_.theme;
    pairing_panel_.begin(canvas, theme, {300, 170, 1320, 730});
    ui::text(list, fonts.display, tr("Pair a phone"), 380, 255, 54, theme.text);
    ui::text(list, fonts.regular, tr("Use the same Wi-Fi as your PS5."), 380, 305, 26,
             theme.text_muted);
    if (pair_qr_size_ > 0)
    {
        const float cell = std::floor(380.0f / (pair_qr_size_ + 8));
        const float size = cell * (pair_qr_size_ + 8);
        const float left = 380.0f, top = 350.0f;
        list.rounded_rect({left, top, size, size}, 0, tone::qr_paper);
        for (int y = 0; y < pair_qr_size_; ++y)
            for (int x = 0; x < pair_qr_size_; ++x)
                if (pair_qr_[static_cast<size_t>(y * pair_qr_size_ + x)])
                    list.rounded_rect({left + (x + 4) * cell, top + (y + 4) * cell, cell, cell}, 0,
                                      tone::qr_ink);
    }
    ui::text(list, fonts.semibold, tr("1. Scan to open the remote"), 825, 390, 30, theme.text);
    ui::text(list, fonts.regular, pair_url_.empty() ? tr("Remote unavailable") : pair_url_, 825,
             442, 28, theme.text_muted);
    ui::text(list, fonts.semibold, tr("2. Enter this code on your phone"), 825, 515, 30,
             theme.text);
    if (!pair_code_.empty())
    {
        ui::text(list, fonts.mono, pair_code_, 825, 620, 78, tone::accent);
        ui::text(list, fonts.regular,
                 locale::count("Expires in %s second", "Expires in %s seconds", pair_seconds_), 825,
                 680, 26, theme.text_muted);
    }
    else
    {
        ui::text(list, fonts.semibold, tr("Code expired or unavailable"), 825, 602, 28,
                 tone::accent);
    }
    ui::text(list, fonts.regular, tr("Your browser reconnects automatically on future visits."),
             380, 800, 26, theme.text_muted);
    widgets::Panel::end(list);
}

void App::show_tab(int index, bool glide)
{
    if (index == tabs_.active())
        return;
    tabs_.set_active(index, !glide);
    tab_changed();
}

void App::tab_changed()
{
    storage_wanted_ = StorageAction::none; // its screen was left
    static_assert(kVod == ViewState::on_demand_tab);
    if (tabs_.active() != kVod)
        shared_.model.set_vod_overview(false);
    shared_.model.view.tab = tabs_.active();
    diag::event("tab %s", kTabNames[std::clamp(tabs_.active(), 0, kTabCount - 1)]);
    page_age_ = 0.0f;
    switch (tabs_.active())
    {
    case kHome:
        home_.update();
        break;
    case kLive:
        browse_.show(false);
        break;
    case kFavorites:
        browse_.show(true);
        break;
    case kSources:
        sources_.enter();
        break;
    case kVod:
        vod_.enter();
        break;
    case kSettings:
        form_.enter();
        break;
    default:
        break;
    }
}

bool App::screen_at_top() const
{
    switch (tabs_.active())
    {
    case kHome:
        return home_.at_top();
    case kLive:
    case kFavorites:
        return browse_.at_top();
    case kVod:
        return vod_.at_top();
    case kSources:
        return sources_.at_top();
    case kSettings:
        return form_.focus() <= form_top_;
    default:
        return true;
    }
}

void App::focus_tabs(bool focused, ui::Feedback &feedback)
{
    tabs_forced_ = false;
    tabs_focused_ = focused;
    search_focused_ = false;
    tabs_.set_focused(focused);
    feedback.play(audio::Cue::focus, focused ? 1.03f : 0.97f);
}

void App::open_search(ui::Feedback &feedback)
{
    focus_tabs(false, feedback);
    start_search(feedback);
}

void App::start_search(ui::Feedback &feedback)
{
    search_.open(feedback, search_type());
}

// Search starts on the type of the screen it was opened from; On demand uses it too (Triangle
// is Search on every screen), on Movies or Series.
SearchType App::search_type() const
{
    switch (tabs_.active())
    {
    case kLive:
    case kFavorites:
        return SearchType::live;
    case kVod:
        return shared_.model.view.vod_kind == static_cast<int>(VodKind::movies) ? SearchType::movies
               : shared_.model.view.vod_kind >= 0                               ? SearchType::series
                                                                                : SearchType::all;
    default:
        return SearchType::all;
    }
}

// The TV remote has no L1, R1 or Triangle: arrows reach the tabs and search.
void App::handle_tabs(const InputFrame &input, ui::Feedback &feedback)
{
    // Over a Favorites list with nothing in it, however the tab bar was reached, Triangle
    // still opens the search, as the screen's own Triangle would.
    // Triangle is Search on the tab bar too, on the tab's type as the Search button opens it
    // (Home: All).
    if (input.is_pressed(Action::north))
    {
        open_search(feedback);
        return;
    }
    // And a search that emptied it, which leaves the focus here, is cleared by Back here.
    if (searchable_from_tabs() && shared_.model.narrowed() && input.is_pressed(Action::back))
    {
        shared_.model.clear_narrowing();
        feedback.play(audio::Cue::back);
        shared_.messages.confirm(ToastCode::search_cleared);
        return;
    }
    if (input.nav != Direction::none || input.is_pressed(Action::confirm))
        tabs_forced_ = false; // the viewer is on the tab bar now
    if (search_focused_)
    {
        if (input.is_pressed(Action::confirm))
            open_search(feedback);
        else if (input.nav == Direction::right)
        {
            search_focused_ = false;
            tabs_.set_focused(true);
            feedback.play(audio::Cue::focus);
        }
        else if (input.nav == Direction::down)
            focus_tabs(false, feedback);
        else if (input.nav == Direction::left && !input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        return;
    }
    if (input.nav == Direction::left && tabs_.active() == kHome)
    {
        if (!input.nav_repeat)
        {
            search_focused_ = true;
            tabs_.set_focused(false);
            feedback.play(audio::Cue::focus);
        }
        return;
    }
    if (input.nav == Direction::left || input.nav == Direction::right)
    {
        shared_.model.cancel_home_play();
        if (tabs_.handle(input, feedback) == ui::Event::changed)
            tab_changed();
        return;
    }
    // Back on the tab bar does nothing: there is no level above it. Nor does Down onto a
    // screen with nothing to focus.
    if (input.nav == Direction::down || input.is_pressed(Action::confirm))
    {
        if (screen_takes_focus())
            focus_tabs(false, feedback);
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
    }
}

bool App::searchable_from_tabs() const
{
    return tabs_.active() == kFavorites && !screen_takes_focus();
}

bool App::screen_takes_focus() const
{
    switch (tabs_.active())
    {
    case kAbout:
        return false;
    case kHome:
        return home_.takes_focus();
    case kLive:
    case kFavorites:
        return browse_.takes_focus();
    case kVod:
        return vod_.takes_focus();
    default:
        return true;
    }
}

void App::refresh(ui::Feedback &feedback)
{
    if (tabs_.active() == kVod)
    {
        vod_.refresh();
        feedback.play(audio::Cue::select);
        return;
    }
    Model &model = shared_.model;
    // Running already: nothing to say, the corner shows Refreshing.
    if (model.refreshing())
    {
        feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        return;
    }
    feedback.play(audio::Cue::select);
    model.refresh(true);
}

// A refused step's reason is its field's message, on the form sheet and in the keyboard's title.
void App::sync_form_field()
{
    std::optional<widgets::FieldMessage> refused;
    if (const auto why = shared_.model.form().error())
    {
        Notice notice;
        notice.level = Level::error;
        notice.code = *why;
        refused = widgets::FieldMessage{notice_text(notice).title};
    }
    shared_.messages.set_field(FieldId::form_step, refused);
}

void App::sync_messages(ui::Feedback &feedback)
{
    Messages &messages = shared_.messages;
    const Model &model = shared_.model;
    if (model.parental().unlocked())
        messages.drop_unlock(); // nothing left to unlock
    messages.expire(static_cast<std::int64_t>(platform::unix_time()), model.selected_source_id());
    const auto shown = messages.blocking();
    if (!shown)
    {
        message_dialog_.dismiss();
        shown_dialog_ = 0;
        return;
    }
    // The one on screen went (expired, or unlocked elsewhere): the next takes its place.
    if (message_dialog_.is_open() && shown->serial != shown_dialog_)
        message_dialog_.dismiss();
    if (message_dialog_.is_open())
        return;
    // One layer at a time: a dialog waits for the keyboard, a form's step and every sheet; an
    // Unlock may come over the USB and sharing sheets, which ask for the PIN themselves.
    const bool unlock =
        std::any_of(shown->verbs.begin(), shown->verbs.end(),
                    [](const widgets::DialogVerb &verb) { return verb.verb == widgets::Verb::unlock; });
    const bool sheet = storage_dialog_.is_open() || share_sheet_.is_open();
    if (text_.text_pending() || model.pin_prompt() || form_sheet_.is_open() ||
        failure_.is_open() || update_.is_open() || (sheet && !unlock) || storage_busy_ ||
        storage_wanted_ != StorageAction::none || pairing_open_ || intro_ >= 0.0f)
        return;
    message_dialog_.open(widgets::dialog_content(*shown), feedback);
    shown_dialog_ = shown->serial;
    dialog_opened_ms_ = platform::monotonic_us() / 1000u;
}

void App::answer_message(const widgets::DialogView &view, widgets::Verb verb,
                         ui::Feedback &feedback)
{
    Model &model = shared_.model;
    switch (verb)
    {
    case widgets::Verb::back:
        break;
    case widgets::Verb::watch:
        if (!model.play_channel(view.channel))
        {
            feedback.play(audio::Cue::error);
            shared_.messages.unplayable(model.channel_locked(view.channel),
                                        model.viewing_reason());
        }
        break;
    case widgets::Verb::choose:
        search_.dismiss();
        guide_sheet_.open_jobs(feedback);
        break;
    case widgets::Verb::unlock:
        model.parental_action(Model::ParentalAction::unlock);
        break;
    case widgets::Verb::remove:
        sources_.remove(view.target, feedback);
        break;
    case widgets::Verb::remove_folder:
        library_sheet_.remove_folder(view.folder, feedback);
        break;
    }
}

void App::open_failure(ui::Feedback &feedback)
{
    const PlaybackFailure *failure = shared_.model.failure();
    if (failure == nullptr)
        return;
    iptv::Channel named;
    named.name = saved_episode_text(failure->channel_name, failure->numbered_episode);
    ui::DialogContent content;
    content.icon = ui::StatusKind::danger;
    content.title = locale::fill(tr("Couldn't open %s"), {shown_name(shared_.fonts, named)});
    content.body = failure->reason;
    diag::event("failure dialog: \"%s\" attempts=%u retry=%d reason=\"%s\"",
                failure->channel_name.c_str(), failure->attempts, failure->can_retry ? 1 : 0,
                failure->reason.c_str());
    if (failure->attempts > 1)
        content.body +=
            "\n" + locale::count("Its only address was tried.",
                                 "All %s of its addresses were tried.", failure->attempts);
    if (failure->can_retry)
        content.buttons = {{tr("Try again"), ui::ButtonKind::primary},
                           {tr("Back to the channels")}};
    else
        content.buttons = {{tr("Back to the channels"), ui::ButtonKind::primary}};
    failure_.open(std::move(content), feedback);
}

void App::apply_settings()
{
    Settings next = shared_.settings;
    next.reduced_motion = form_.toggle_value(kRowMotion);
    next.sounds = form_.toggle_value(kRowSounds);
    next.interface_language = form_.choice_index(kRowLanguage);
    next.theme = form_.choice_index(kRowTheme);
    next.larger_text = form_.toggle_value(kRowLargeText);
    next.high_contrast = form_.toggle_value(kRowContrast);
    const int delays[] = {0, 1, 5, 10};
    next.screensaver_minutes = delays[std::clamp(form_.choice_index(kRowScreensaver), 0, 3)];
    next.volume = static_cast<int>(form_.slider_value(kRowVolume));
    next.audio_normalization = form_.choice_index(kRowAudioNormalization);
    next.audio_surround = form_.choice_index(kRowAudioOutput) == 1;
    next.resolution = form_.choice_index(kRowResolution) == Settings::kFullHd ? Settings::kFullHd
                                                                              : Settings::kBest;
    next.diagnostics = form_.toggle_value(kRowDiagnostics);
    next.stats_line = form_.toggle_value(kRowStatsLine);
    next.hide_failed = form_.toggle_value(kRowHideFailed);
    next.resume_last = form_.toggle_value(kRowResume);
    next.live_preview = form_.toggle_value(kRowPreview);
    shared_.model.set_hide_failed(next.hide_failed);
    if (next == shared_.settings)
        return;
    // Said before it goes quiet and after it starts, so both ends are in the log.
    if (shared_.settings.diagnostics && !next.diagnostics)
        diag::event("diagnostic log turned off in Settings");
    diag::set_enabled(next.diagnostics);
    if (!shared_.settings.diagnostics && next.diagnostics)
        diag::event("diagnostic log turned on in Settings");
    shared_.set_settings(next);
    settings_changed_ = true;
    diag::event("settings: reduce motion=%d sounds=%d volume=%d menu sharpness=%d diagnostics=%d "
                "normalization=%d surround=%d",
                next.reduced_motion ? 1 : 0, next.sounds ? 1 : 0, next.volume, next.resolution,
                next.diagnostics ? 1 : 0, next.audio_normalization,
                next.audio_surround ? 1 : 0);
}

void App::handle_screen(const InputFrame &input, ui::Feedback &feedback)
{
    Model &model = shared_.model;
    // These own the controller, Options, L1/R1 and Circle included.
    if (tabs_.active() == kSources && sources_.owns_input())
    {
        sources_.handle(input, feedback);
        return;
    }
    // A sheet over the screen: one layer, Back closes it, and Options too.
    if (tabs_.active() == kVod && vod_.versions_open())
    {
        vod_.handle(input, feedback);
        return;
    }
    // The letter jump is a layer over its list: it owns the controller until Cross or Circle.
    if (letters_open())
    {
        if (input.is_pressed(Action::back))
        {
            if (browsing())
                browse_.back(feedback);
            else if (vod_.back())
                feedback.play(audio::Cue::back);
        }
        else if (browsing())
            browse_.handle(input, feedback);
        else
            vod_.handle(input, feedback);
        return;
    }
    if (multiview_.choosing() && (input.is_pressed(Action::back) || input.is_pressed(Action::l3)))
    {
        multiview_.cancel_choice();
        return;
    }
    if (browsing() && input.is_pressed(Action::l3))
    {
        if (multiview_.pinned())
        {
            multiview_.stop();
            return;
        }
        const auto channel = browse_.focused();
        model.block_source_check(true);
        shared_.preview.clear();
        multiview_.open(channel ? std::string(channel->id) : std::string());
        return;
    }
    if (browsing() && !multiview_.choosing() && input.is_pressed(Action::r3))
    {
        const auto channel = browse_.focused();
        guide_sheet_.open(channel ? channel->id : std::string_view(), feedback);
        return;
    }
    if (browsing() && input.is_pressed(Action::touch))
    {
        const auto channel = browse_.focused();
        library_sheet_.open(tabs_.active() == kFavorites,
                            channel ? std::string(channel->id) : std::string(), feedback,
                            !multiview_.choosing());
        return;
    }
    const int turn = input.is_pressed(Action::page_next)   ? 1
                     : input.is_pressed(Action::page_prev) ? -1
                                                           : 0;
    if (turn != 0)
    {
        if (multiview_.choosing())
        {
            show_tab(tabs_.active() == kLive ? kFavorites : kLive, true);
            return;
        }
        model.cancel_home_play();
        if (tabs_.step(turn, input, feedback) == ui::Event::changed)
            tab_changed();
        return;
    }
    if (input.is_pressed(Action::menu))
    {
        if (tabs_.active() == kVod && vod_.takes_options())
            vod_.handle(input, feedback); // a movie's Version menu
        else
            refresh(feedback);
        return;
    }
    if (multiview_.choosing())
    {
        tabs_focused_ = search_focused_ = false; // choosing keeps to Live TV and Favorites
        tabs_.set_focused(false);
    }
    if (tabs_focused_)
    {
        handle_tabs(input, feedback);
        return;
    }
    // A fresh Up at the top of a screen goes to the tab bar; a held one stops there.
    if (input.nav == Direction::up && !input.nav_repeat && !multiview_.choosing() &&
        screen_at_top())
    {
        focus_tabs(true, feedback);
        return;
    }
    if (input.is_pressed(Action::back))
    {
        if (model.cancel_home_play())
        {
            feedback.play(audio::Cue::back);
            return;
        }
        // Back goes up one level, keeping the focus: a search is cleared, then the screen's
        // own levels, then the tab bar. The category chip stays: Back never undoes a choice.
        if (browsing() && model.narrowed())
        {
            model.clear_narrowing();
            feedback.play(audio::Cue::back);
            shared_.messages.confirm(ToastCode::search_cleared);
        }
        else if (browsing() && browse_.back(feedback))
        {
        }
        else if (tabs_.active() == kVod && vod_.back())
        {
            feedback.play(audio::Cue::back);
        }
        else if (!multiview_.choosing())
            focus_tabs(true, feedback);
        return;
    }

    switch (tabs_.active())
    {
    case kLive:
    case kFavorites:
        browse_.set_selection_mode(multiview_.choosing());
        switch (browse_.handle(input, feedback))
        {
        case BrowseScreen::Result::selected:
        {
            const auto channel = browse_.focused();
            if (!channel || !multiview_.choose(std::string(channel->id)))
                shared_.messages.unplayable(channel && model.channel_locked(channel->id),
                                            model.viewing_reason());
            break;
        }
        case BrowseScreen::Result::search:
            start_search(feedback);
            break;
        case BrowseScreen::Result::sources:
            show_tab(kSources, true);
            break;
        default:
            break;
        }
        break;
    case kHome:
        if (input.is_pressed(Action::north))
            start_search(feedback);
        else
        {
            home_.handle(input, feedback);
            if (home_.take_wants_sources())
                show_tab(kSources, true);
            if (home_.take_wants_live())
                show_tab(kLive, true);
        }
        break;
    case kSources:
        sources_.handle(input, feedback);
        break;
    case kVod:
        if (input.is_pressed(Action::north))
            start_search(feedback);
        else
        {
            vod_.handle(input, feedback);
            if (vod_.take_wants_sources())
                show_tab(kSources, true);
        }
        break;
    case kSettings:
    {
        const ui::Event event = form_.handle(input, feedback);
        if (event == ui::Event::changed && form_.changed_id() == kRowAudioOutput &&
            !shared_.model.require_parent())
        {
            form_.set_choice(kRowAudioOutput, shared_.settings.audio_surround ? 1 : 0);
            break;
        }
        if (event == ui::Event::changed && form_.changed_id() == kRowSleep)
            shared_.model.sleep_timer.arm(static_cast<unsigned>(form_.choice_index(kRowSleep)),
                                          platform::monotonic_us());
        else if (event == ui::Event::changed && form_.changed_id() >= kRowAllowance &&
                 form_.changed_id() <= kRowWake)
        {
            shared_.model.set_viewing_limits(kAllowances[form_.choice_index(kRowAllowance)],
                                             form_.choice_index(kRowBedtime) == 0
                                                 ? -1
                                                 : (form_.choice_index(kRowBedtime) - 1) * 30,
                                             form_.choice_index(kRowWake) * 30);
        }
        else if (event == ui::Event::changed)
            apply_settings();
        else if (event == ui::Event::activated && form_.changed_id() == kRowUpdate)
            refresh(feedback);
        else if (event == ui::Event::activated && form_.changed_id() == kRowPair)
        {
            pairing_open_ = pair_requested_ = true;
            diag::event("pairing screen opened");
        }
        else if (event == ui::Event::activated && form_.changed_id() == kRowForgetPhones)
            forget_requested_ = true;
        else if (event == ui::Event::activated && form_.changed_id() >= kRowParentPin &&
                 form_.changed_id() <= kRowRemovePin)
        {
            const Model::ParentalAction actions[] = {
                Model::ParentalAction::set_pin, Model::ParentalAction::unlock,
                Model::ParentalAction::lock, Model::ParentalAction::kids,
                Model::ParentalAction::remove_pin};
            shared_.model.parental_action(actions[form_.changed_id() - kRowParentPin]);
        }
        else if (event == ui::Event::activated && form_.changed_id() == kRowBackup)
            open_storage(StorageAction::backup);
        else if (event == ui::Event::activated && form_.changed_id() == kRowRestore)
            open_storage(StorageAction::restore);
        else if (event == ui::Event::activated && form_.changed_id() == kRowReport)
            open_storage(StorageAction::report);
        else if (event == ui::Event::activated && form_.changed_id() == kRowShare)
        {
            stop_preview();
            share_sheet_.open(pair_url_);
        }
        break;
    }
    default:
        break; // About is read, not operated
    }
}

void App::follow_channel(float dt)
{
    const std::optional<iptv::ChannelView> channel = browsing() ? browse_.focused() : std::nullopt;
    if (channel)
    {
        const ArtColors colors = art_colors(channel->id);
        lean_.target(colors.accent);
        lean_dark_.target(colors.top);
    }
    lean_amount_.target = channel ? 0.15f : 0.0f;
    lean_.update(dt, 3.5f);
    lean_dark_.update(dt, 3.5f);
    lean_amount_.update(dt, 3.5f);
    if (!shared_.settings.reduced_motion)
        drift_ += dt;
}

void App::play_intro()
{
    intro_ = shared_.settings.reduced_motion ? -1.0f : 0.0f;
}

bool App::accepts_remote_search() const
{
    const auto &model = shared_.model;
    if (model.pin_prompt() || storage_busy_ || storage_open() || update_.is_open() ||
        failure_.is_open())
        return false;
    // Typed on the phone, it fills a form's step; never its password.
    if (model.form().open())
        return !FormFlow::password(model.form().field());
    return (browsing() || tabs_.active() == kHome) && !library_sheet_.is_open() &&
           !guide_sheet_.is_open();
}

bool App::remote_search(const char *query)
{
    if (!accepts_remote_search() || query == nullptr)
        return false;
    idle_seconds_ = 0;
    sleeping_ = false;
    if (shared_.model.form().open())
        return shared_.model.type_form(query);
    // Typed on the phone: it answers the open search, or replaces whatever was asked.
    if (!text_.answer(TextField::channel_search, query))
    {
        text_.cancel_all();
        shared_.model.set_query(query);
    }
    if (tabs_.active() == kHome)
        show_tab(kLive, true);
    search_.dismiss();
    intro_ = -1.0f;
    return true;
}

void App::update(const InputFrame &input, float dt, ui::Feedback &feedback)
{
    const bool activity = input.pressed || input.held || input.nav != Direction::none ||
                          std::abs(input.stick_x) > .1f || std::abs(input.stick_y) > .1f ||
                          std::abs(input.stick2_x) > .1f || std::abs(input.stick2_y) > .1f;
    const bool waking = sleeping_ && activity;
    idle_seconds_ = activity || multiview_.active() ? 0 : idle_seconds_ + std::max(0.0f, dt);
    sleeping_ = shared_.settings.screensaver_minutes > 0 &&
                idle_seconds_ >= shared_.settings.screensaver_minutes * 60;
    if (waking)
    {
        step({}, dt, feedback);
        return;
    }
    if (intro_ < 0.0f)
    {
        step(input, dt, feedback);
        return;
    }
    // The opening plays over the app, which keeps loading under it and is
    // not handed the controller. A button goes straight to its last moment.
    intro_ += dt;
    if (input.pressed != 0 && intro_ < kIntroHold)
        intro_ = kIntroHold;
    if (intro_ >= kIntroEnd)
        intro_ = -1.0f;
    InputFrame none;
    step(none, dt, feedback);
}

void App::step(const InputFrame &physical, float dt, ui::Feedback &feedback)
{
    InputFrame input = physical;
    if (interface_rtl())
    {
        if (input.nav == Direction::left)
            input.nav = Direction::right;
        else if (input.nav == Direction::right)
            input.nav = Direction::left;
        const auto swap = [](std::uint32_t bits)
        {
            const auto left = 1u << static_cast<unsigned>(Action::left),
                       right = 1u << static_cast<unsigned>(Action::right);
            return (bits & ~(left | right)) | ((bits & left) ? right : 0) |
                   ((bits & right) ? left : 0);
        };
        input.pressed = swap(input.pressed);
        input.released = swap(input.released);
        input.held = swap(input.held);
        input.stick_x = -input.stick_x;
    }
    // Looking for the drives: Back gives it up, and nothing else is taken meanwhile.
    if (storage_wanted_ != StorageAction::none)
    {
        if (input.is_pressed(Action::back) || input.is_pressed(Action::menu) ||
            shared_.model.closes() != storage_closes_)
            storage_wanted_ = StorageAction::none;
        input = {};
    }
    if (storage_busy_)
    {
        shared_.clock += dt;
        if (storage_waiting_ && (input.is_pressed(Action::back) || input.is_pressed(Action::menu)))
        {
            storage_busy_ = storage_waiting_ = false;
            storage_cancelled_ = true;
        }
        return;
    }
    // Any press ends a running pop; an arrow that moved the focus starts the next
    // one. A blocked arrow plays the refusal cue instead and leaves the ring still.
    if (motion::pressed(input))
        shared_.focus_pop.cut();
    struct Arrival
    {
        FocusPop &pop;
        const ui::Feedback &feedback;
        std::size_t before;
        bool arrow;
        float dt;
        bool reduce;
        bool settled = false;
        void settle()
        {
            if (std::exchange(settled, true))
                return;
            if (arrow && moved(feedback, before))
                pop.arrive();
            pop.update(dt, reduce);
        }
        ~Arrival()
        {
            settle();
        }
    } arrival{shared_.focus_pop,
              feedback,
              feedback.cues.size(),
              input.nav != Direction::none && !input.nav_repeat,
              dt,
              shared_.settings.reduced_motion};
    Model &model = shared_.model;
    if (!model.pin_prompt() && !text_.password_open() && diag::enabled() &&
        (input.pressed != 0 || (input.nav != Direction::none && !input.nav_repeat)))
    {
        // What the viewer did, and where the interface was when they did it.
        std::string buttons;
        for (unsigned bit = 0; bit < std::size(kActionNames); ++bit)
            if ((input.pressed & (1u << bit)) != 0)
                buttons += std::string(buttons.empty() ? "" : "+") + kActionNames[bit];
        const unsigned direction = static_cast<unsigned>(input.nav);
        diag::event("input %s%s%s on %s%s%s%s%s", buttons.c_str(),
                    !buttons.empty() && input.nav != Direction::none ? " " : "",
                    input.nav != Direction::none && direction < std::size(kDirectionNames)
                        ? kDirectionNames[direction]
                        : "",
                    kTabNames[std::clamp(tabs_.active(), 0, kTabCount - 1)],
                    search_.is_open() ? " (search open)" : "",
                    failure_.is_open() ? " (failure dialog)" : "",
                    update_.stage() != UpdateSheet::Stage::closed ? " (update dialog)" : "",
                    pairing_open_ ? " (pairing screen)" : "");
    }
    const bool reduced = shared_.settings.reduced_motion;
    shared_.clock += dt;
    page_age_ += dt;

    // The keyboard is first in the Back order, and has the input while it is up.
    const bool was_typing = text_.text_pending();
    if (was_typing && input.is_pressed(Action::back))
    {
        text_.cancel_all();
        feedback.play(audio::Cue::back);
    }
    const bool was_pin_prompt = model.pin_prompt();
    {
        const diag::FramePart timed(diag::FramePhase::poll);
        text_.poll();
        model.poll();
    }
    if (storage_wanted_ != StorageAction::none && model.usb_scanned(storage_scan_))
    {
        if (model.usb_scanned_root() != usb_root_) // another root's since: again
            storage_scan_ = model.scan_usb(usb_root_);
        else
            storage_found(std::exchange(storage_wanted_, StorageAction::none), feedback);
    }
    // A form the Model opened this frame has this frame's press too.
    const bool typing = was_typing || text_.text_pending() || model.text_asked();
    Messages &messages = shared_.messages;
    for (const Notice &notice : model.take_notices())
    {
        const Pattern pattern = messages.route(notice);
        diag::event("notice level=%d \"%s\" | %s (%s)", static_cast<int>(notice.level),
                    notice.title.c_str(), notice.body.c_str(), pattern_name(pattern));
    }
    messages.update(model.sources_health(), platform::monotonic_us() / 1000u);
    if (tabs_.active() == kSources)
        messages.sources_opened();
    if (tabs_.active() == kAbout)
        messages.about_opened();
    if (messages.toast_serial() != toast_heard_)
    {
        toast_heard_ = messages.toast_serial();
        feedback.play(audio::Cue::notify);
    }

    // A newer version: offered when the app can install it itself, otherwise said on About.
    platform::UpdateOffer offer;
    if (platform::update_take(&offer))
    {
        diag::event("update offered: %s (installed %s, available %s, %llu bytes, installable=%d, "
                    "notes %zu bytes)",
                    offer.version.c_str(), offer.installed.c_str(), offer.available.c_str(),
                    static_cast<unsigned long long>(offer.size), offer.installable ? 1 : 0,
                    offer.notes.size());
        if (offer.installable)
        {
            search_.dismiss();
            update_.open(std::move(offer), feedback);
        }
        else
            messages.offer_update(offer.version);
    }

    // A channel that would not open is the first thing said when the menu
    // comes back.
    if (model.failure() != nullptr && !failure_seen_)
    {
        failure_seen_ = true;
        search_.dismiss();
        open_failure(feedback);
    }

    sync_form_field();
    form_sheet_.sync(typing, feedback);
    sync_messages(feedback);

    // ---- input goes to whatever is on top ----
    if (input.pressed != 0 || input.nav != Direction::none)
        model.resume_last(false);
    if (typing || was_pin_prompt || model.pin_prompt())
    {
        // The keyboard owns the input; nothing under it moves.
    }
    else if (form_sheet_.is_open())
        form_sheet_.handle(input, feedback); // Back keeps the draft; Cancel throws it away
    else if (message_dialog_.is_open())
    {
        // A dialog that came by itself takes no Cross in its first moment: a press meant for
        // the screen under it.
        const auto front = messages.blocking();
        const bool early = front && front->unprompted &&
                           platform::monotonic_us() / 1000u - dialog_opened_ms_ < kDialogHoldMs;
        const ui::Event event =
            early && input.is_pressed(Action::confirm) ? ui::Event::none
                                                       : message_dialog_.handle(input, feedback);
        widgets::follow_focus(message_dialog_);
        if (event == ui::Event::activated || event == ui::Event::cancelled)
        {
            const auto shown = messages.blocking();
            const int choice = message_dialog_.choice();
            message_dialog_.dismiss();
            // Changed under the press (gone, or shown again otherwise): the press means nothing.
            const bool same = shown && shown->serial == shown_dialog_;
            if (same)
                messages.answered();
            if (same && event == ui::Event::activated && choice >= 0 &&
                static_cast<std::size_t>(choice) < shown->verbs.size())
                answer_message(*shown, shown->verbs[static_cast<std::size_t>(choice)].verb,
                               feedback);
        }
    }
    else if (share_sheet_.is_open())
    {
        share_sheet_.handle(input, feedback);
        auto request = share_sheet_.take_request();
        if (request.action != StorageAction::none)
        {
            storage_action_ = request.action;
            storage_request_ = std::move(request);
            storage_busy_ = true;
            stop_preview();
            return;
        }
    }
    else if (storage_dialog_.is_open())
    {
        const auto event = storage_dialog_.handle(input, feedback);
        widgets::follow_focus(storage_dialog_);
        const int cancel = usb_drives_.size() > 1 ? 2 : 1;
        if (event == ui::Event::activated && storage_dialog_.choice() != cancel)
        {
            if (usb_drives_.size() > 1 && storage_dialog_.choice() == 1)
            {
                usb_choice_ = (usb_choice_ + 1) % usb_drives_.size();
                storage_question(feedback);
            }
            else
            {
                if (storage_action_ != StorageAction::report && !model.require_parent())
                    return;
                storage_request_ = {storage_action_, usb_drives_[usb_choice_]};
                storage_busy_ = true;
                stop_preview();
                return;
            }
        }
    }
    else if (pairing_open_)
    {
        if (input.is_pressed(Action::back))
            pairing_open_ = false;
        else if (input.is_pressed(Action::confirm) && pair_seconds_ == 0)
        {
            pair_requested_ = true;
        }
    }
    else if (update_.is_open())
    {
        update_.handle(input, feedback);
    }
    else if (failure_.is_open())
    {
        const ui::Event event = failure_.handle(input, feedback);
        widgets::follow_focus(failure_);
        if (event == ui::Event::activated || event == ui::Event::cancelled)
        {
            const bool retry = event == ui::Event::activated && failure_.choice() == 0 &&
                               model.failure() != nullptr && model.failure()->can_retry;
            if (retry)
                model.retry_failure();
            else
                model.dismiss_failure();
            failure_seen_ = false;
        }
    }
    else if (multiview_.is_open())
    {
        multiview_.handle(input, feedback);
    }
    else if (search_.is_open())
    {
        search_.handle(input, feedback);
        if (const auto navigation = search_.take_navigation())
        {
            search_.dismiss();
            if (navigation->kind == Model::SearchResult::Kind::show)
                show_tab(kVod, true);
            else
            {
                model.set_group(Group::all); // first: from Favorites, the chip goes too
                model.clear_filters();
                guide_sheet_.open(navigation->id, feedback, navigation->programme_start);
            }
        }
    }
    else if (library_sheet_.is_open())
    {
        library_sheet_.handle(input, feedback);
    }
    else if (guide_sheet_.is_open())
    {
        guide_sheet_.handle(input, feedback);
    }
    else
    {
        handle_screen(input, feedback);
    }
    text_.open_wanted();
    browse_.set_selection_mode(multiview_.choosing());
    if (intro_ < 0 && !multiview_.active() && !update_.is_open() && !failure_.is_open() &&
        !library_sheet_.is_open() && !guide_sheet_.is_open() && !search_.is_open() &&
        !pairing_open_ && !storage_open() && !was_pin_prompt && !model.pin_prompt())
        model.resume_last(shared_.settings.resume_last && input.pressed == 0 &&
                          input.nav == Direction::none);

    // ---- everything moves every frame ----
    tabs_.style.reduced_motion = reduced;
    form_.style.reduced_motion = reduced;
    failure_.style.reduced_motion = reduced;

    const auto &parental = model.parental();
    form_.set_choice(kRowSleep, static_cast<int>(model.sleep_timer.choice()));
    const auto remaining = model.sleep_timer.remaining_minutes(platform::monotonic_us());
    form_.set_value_text(kRowSleepRemaining, remaining ? locale::duration(remaining) : tr("Off"));
    form_.set_value_text(kRowParentState, !parental.valid()     ? tr("Settings unreadable - locked")
                                          : !parental.enabled() ? tr("No PIN")
                                          : parental.kids_only() ? tr("Kids only")
                                          : parental.unlocked()  ? tr("Unlocked this session")
                                                                 : tr("Adult content locked"));
    for (unsigned i = 0; i < std::size(kAllowances); ++i)
        if (kAllowances[i] == parental.allowance())
            form_.set_choice(kRowAllowance, i);
    form_.set_choice(kRowBedtime, parental.bedtime() < 0 ? 0 : parental.bedtime() / 30 + 1);
    form_.set_choice(kRowWake, parental.wake() / 30);
    for (int row : {kRowAllowance, kRowBedtime, kRowWake})
        form_.set_disabled(row, !parental.enabled() || !parental.unlocked());
    const auto *limit_reason = parental.viewing_reason(platform::unix_time());
    form_.set_value_text(kRowViewingRemaining,
                         limit_reason ? tr(limit_reason)
                         : parental.limits_enabled() && parental.allowance()
                             ? locale::duration(static_cast<unsigned>(
                                   (parental.remaining_seconds(platform::unix_time()) + 59) / 60))
                             : tr("Off"));
    form_.set_value_text(kRowViewingClock,
                         locale::date_time(static_cast<std::int64_t>(platform::unix_time())));
    form_.set_disabled(kRowRemovePin, !parental.enabled() || !parental.unlocked());
    form_.set_disabled(kRowKids, !parental.enabled());
    form_.set_disabled(kRowParentUnlock, !parental.enabled() || parental.unlocked());
    form_.set_disabled(kRowParentLock, !parental.enabled() || !parental.unlocked());
    form_.set_value_text(kRowChannels, model.has_catalog() ? locale::number(model.counts().channels)
                                                           : tr("None yet"));
    form_.set_value_text(kRowMovies, title_count(model.counts().movies));
    form_.set_value_text(kRowShows, title_count(model.counts().shows));
    // The input is handled: its cues say whether the arrow moved the focus. Read before
    // toasts add theirs and before muted sounds are cleared.
    arrival.settle();
    follow_channel(dt);

    // A screen with nothing to focus leaves the focus on the tab bar.
    // Choosing for multiview keeps to the screen: it is never forced onto the tab bar.
    if (!tabs_focused_ && !screen_takes_focus() && !multiview_.choosing())
    {
        tabs_focused_ = tabs_forced_ = true;
        search_focused_ = false;
        tabs_.set_focused(true);
    }
    else if (tabs_forced_ && tabs_focused_ && screen_takes_focus())
    {
        tabs_focused_ = tabs_forced_ = false;
        tabs_.set_focused(false);
    }
    // The kit's tab bar and form glide and fade whatever their style says: with Reduce
    // motion they are settled at once (their springs are exact, so a long step lands).
    const float settle = reduced ? 1.0f : dt;
    // The tab bar's ring only while nothing above it has the focus (the search drawer, a
    // sheet, a dialog).
    tabs_.set_focused(tabs_focused_ && !search_focused_ && !search_.is_open() &&
                      !library_sheet_.is_open() && !guide_sheet_.is_open() && !failure_.is_open() &&
                      !update_.is_open() && !storage_dialog_.is_open() && !share_sheet_.is_open() &&
                      !form_sheet_.is_open() && !message_dialog_.is_open() && !pairing_open_);
    tabs_.update(settle);
    search_focus_.target = search_focused_ ? 1.0f : 0.0f;
    search_focus_.update(dt, 18.0f);
    // One ring: the screen's only while nothing above it has the focus.
    shared_.sheet_focused = !failure_.is_open() && !update_.is_open() &&
                            !storage_dialog_.is_open() && !form_sheet_.is_open() &&
                            !message_dialog_.is_open() &&
                            !share_sheet_.is_open() && !storage_busy_ && !pairing_open_;
    shared_.screen_focused = shared_.sheet_focused && !tabs_focused_ && !search_focused_ &&
                             !search_.is_open() && !library_sheet_.is_open() &&
                             !guide_sheet_.is_open() && !vod_.versions_open();
    form_.set_active(shared_.screen_focused);
    form_.style.highlight.kind = kit_highlight(shared_.screen_focused);
    browse_.update(dt);
    const bool preview_allowed =
        !sleeping_ && !multiview_.active() && browsing() && shared_.settings.live_preview &&
        intro_ < 0 && !update_.is_open() && !failure_.is_open() && !search_.is_open() &&
        !library_sheet_.is_open() && !guide_sheet_.is_open() && !pairing_open_ && !storage_open();
    model.block_source_check(preview_allowed || multiview_.active() || share_sheet_.is_open());
    const auto focused = preview_allowed ? browse_.focused() : std::nullopt;
    auto preview_request = focused ? model.preview_request(focused->id) : std::nullopt;
    if (!model.viewing_tick(shared_.preview.running() || multiview_.viewing()))
    {
        preview_request.reset();
        multiview_.stop();
    }
    // An address check just let go leaves the network first, and a source check its decoder too.
    const bool connection_busy = model.releasing() || model.source_check_alive();
    if (connection_busy)
        preview_request.reset();
    shared_.preview.update(std::move(preview_request), dt);
    if (!connection_busy)
        multiview_.update(dt);
    if (tabs_.active() == kVod)
        vod_.update(dt);
    if (tabs_.active() == kHome)
        home_.update();
    shared_.art.want_each(search_.is_open()         ? search_.image_urls()
                          : browsing()              ? browse_.image_urls()
                          : tabs_.active() == kVod  ? vod_.image_urls()
                          : tabs_.active() == kHome ? home_.image_urls()
                                                    : std::vector<ArtWant>{});
    sources_.update(dt);
    search_.update(dt);
    library_sheet_.update(dt);
    guide_sheet_.update(dt);
    form_.update(settle);
    failure_.update(dt);
    storage_dialog_.style.reduced_motion = reduced;
    storage_dialog_.update(dt);
    message_dialog_.style.reduced_motion = reduced;
    message_dialog_.update(dt);
    update_.update(dt, feedback);
    share_sheet_.update(dt);
    // The pairing panel follows pairing_open_, which the console's loop also clears.
    if (pairing_open_ && !pairing_panel_.is_open())
        pairing_panel_.open();
    else if (!pairing_open_)
        pairing_panel_.dismiss();
    pairing_panel_.handle(input);
    pairing_panel_.update(dt, reduced);

    if (!shared_.settings.sounds)
        feedback.cues.clear();
}

float App::corner_width(const ui::Fonts &fonts) const
{
    // In the header row at its end, past the R1 glyph: clear of the tabs and of every page.
    const Rect last = tabs_.tab_rect(fonts, kTabCount - 1);
    const float start = last.x + last.w + 20.0f + ui::button_width(ui::Button::r1, 34.0f) + 16.0f;
    return kWidth - kMargin - start;
}

bool App::corner_in_header(const ui::Fonts &fonts) const
{
    // Chosen by the longest word, so the place holds for the language and layout whatever it says.
    const float width = corner_width(fonts);
    for (const auto &words : Messages::corner_words())
        if (!widgets::corner_fits(fonts, {words, true}, width))
            return false;
    return true;
}

void App::draw_corner(ui::Canvas &canvas, float hints_width) const
{
    const auto view = shared_.messages.corner_view();
    if (!view)
        return;
    if (tabs_.active() == kSources && shared_.messages.corner() == Corner::refreshing)
        return; // the refreshing source's row says it
    const float header = corner_width(canvas.fonts);
    if (corner_in_header(canvas.fonts))
    {
        widgets::draw_corner(canvas.list, canvas.fonts, *view, kWidth - kMargin, kHeaderY,
                             shared_.clock, shared_.settings.reduced_motion, header);
        return;
    }
    // Long tabs leave the header too short: the start of the hint row, clear of the hints; with
    // no room there either it is not drawn (Sources' rows still say it).
    const float width = std::min(widgets::kCornerMaxWidth,
                                 kWidth - 2.0f * kMargin - hints_width - 48.0f);
    if (!widgets::corner_fits(canvas.fonts, *view, width))
        return;
    const float w = widgets::corner_rect(canvas.fonts, *view, 0.0f, kHintsY, width).w;
    widgets::draw_corner(canvas.list, canvas.fonts, *view, kMargin + w, kHintsY, shared_.clock,
                         shared_.settings.reduced_motion, width);
}

void App::draw_header(ui::Canvas &canvas) const
{
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    draw_mark(list, kMargin + 22.0f, kHeaderY, 42.0f);
    ui::text(list, fonts.display, "ProsperoTV", kMargin + 58.0f, baseline_for(kHeaderY, 30.0f),
             shared_.settings.larger_text ? 24.0f : 30.0f, shared_.theme.text);

    tabs_.draw(canvas);
    const ui::GlyphStyle glyphs = ui::GlyphStyle::dark();
    const Rect first = tabs_.tab_rect(fonts, 0);
    const Rect last = tabs_.tab_rect(fonts, kTabCount - 1);
    const Rect lens{first.x - 62.0f, kHeaderY - 22.0f, 44.0f, 44.0f};
    draw_focus(list, lens, lens.h * 0.5f, FocusKind::small, search_focus_.value);
    const gfx::Color ink = search_focused_ ? shared_.theme.text : shared_.theme.text_muted;
    list.ring(lens.cx() - 3.0f, lens.cy() - 3.0f, 9.0f, 2.5f, ink);
    list.line(lens.cx() + 4.0f, lens.cy() + 4.0f, lens.cx() + 11.0f, lens.cy() + 11.0f, 3.0f, ink);
    const float l1 = ui::button_width(ui::Button::l1, 34.0f);
    ui::draw_button(list, fonts, glyphs, ui::Button::l1, lens.x - l1 - 16.0f, kHeaderY, 34.0f);
    ui::draw_button(list, fonts, glyphs, ui::Button::r1, last.x + last.w + 20.0f, kHeaderY, 34.0f);
    // A newer version waits on About: a dot on its tab until About is opened.
    if (shared_.messages.update_unseen())
        list.circle(last.x + last.w - 2.0f, kHeaderY - 18.0f, 6.0f, tone::accent);
}

void App::draw_settings(ui::Canvas &canvas) const
{
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    const ui::Theme &theme = shared_.theme;
    const bool reduced = shared_.settings.reduced_motion;
    ui::Painter paint(list, fonts, theme, canvas.glass);

    list.push_opacity(tween::stagger(page_age_, 0, 0.06f, 0.45f));
    ui::text(list, fonts.semibold, tr("HOW THE MENUS BEHAVE"), kMargin, 162.0f, 18.0f,
             tone::accent_text, gfx::Align::left, 4.0f);
    paint.heading(tr("Settings"), kMargin - 3.0f, 224.0f, 60.0f);
    list.pop_opacity();

    list.push_opacity(tween::stagger(page_age_, 1, 0.06f, 0.45f));
    draw_glass(canvas, theme, kSettingsPanel, 26.0f);
    form_.draw(canvas);
    list.pop_opacity();

    // ---- what the app holds right now ----
    const Model &model = shared_.model;
    const float in = tween::stagger(page_age_, 2, 0.06f, 0.45f);
    list.push_opacity(in);
    list.push_transform(1.0f, 0.0f, 0.0f, reduced ? 0.0f : 24.0f * (1.0f - in), 0.0f);
    draw_glass(canvas, theme, kGlancePanel, 26.0f);
    const float x = kGlancePanel.x + 40.0f;
    const float right = kGlancePanel.x + kGlancePanel.w - 40.0f;
    float y = kGlancePanel.y + 56.0f;
    ui::text(list, fonts.semibold, tr("AT A GLANCE"), x, y, 16.0f, tone::accent_text,
             gfx::Align::left, 3.0f);
    y += 22.0f;
    const auto fact = [&](const char *label, const std::string &value)
    {
        y += 58.0f;
        ui::text(list, fonts.regular, label, x, y, 23.0f, theme.text_muted);
        ui::text(list, fonts.semibold, value, right, y, 23.0f, theme.text, gfx::Align::right);
        list.rounded_rect({x, y + 22.0f, right - x, 1.0f}, 0.0f, kWhite.with_alpha(0.1f));
    };
    fact(tr("Source"), source_label(model.active_source()));
    fact(tr("Channels"),
         model.has_catalog() ? locale::number(model.counts().channels) : tr("None yet"));
    fact(tr("Movies"), title_count(model.counts().movies));
    fact(tr("Series"), title_count(model.counts().shows));
    fact(tr("Favorites"), locale::number(model.group_size(Group::favorites)));
    fact(tr("Recent channels"), locale::number(model.group_size(Group::recent)));
    ui::paragraph(list, fonts.regular,
                  tr("Who made ProsperoTV, and how channels get here, is on the About tab."), x,
                  y + 76.0f, 21.0f, right - x, 30.0f, theme.text_muted, 3);
    list.pop_transform();
    list.pop_opacity();
}

void App::draw_about(ui::Canvas &canvas) const
{
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    const ui::Theme &theme = shared_.theme;
    const bool reduced = shared_.settings.reduced_motion;
    ui::Painter paint(list, fonts, theme, canvas.glass);
    const Color rule_color = kWhite.with_alpha(0.12f);

    list.push_opacity(tween::stagger(page_age_, 0, 0.06f, 0.45f));
    ui::text(list, fonts.semibold, tr("CREDITS AND HOW IT WORKS"), kMargin, 162.0f, 18.0f,
             tone::accent, gfx::Align::left, 4.0f);
    paint.heading(tr("About"), kMargin - 3.0f, 224.0f, 60.0f);
    // A version the app cannot install itself: said here, in place of a toast.
    if (const std::string &newer = shared_.messages.update_version(); !newer.empty())
    {
        ui::text(list, fonts.semibold, locale::fill(tr("ProsperoTV %s is available"), {newer}),
                 kWidth - kMargin, 190.0f, 28.0f, theme.text, gfx::Align::right);
        ui::text(list, fonts.regular, tr("Get it from prosperostore.net."), kWidth - kMargin,
                 226.0f, 24.0f, theme.text_muted, gfx::Align::right);
    }
    list.pop_opacity();

    // A panel is written from the top down: each piece leaves `y` where the
    // next one starts.
    float x = 0.0f;
    float width = 0.0f;
    float y = 0.0f;
    const auto kicker = [&](const char *words)
    {
        ui::text(list, fonts.semibold, words, x, y, 16.0f, tone::accent_text, gfx::Align::left,
                 3.0f);
        y += 36.0f;
    };
    const auto words = [&](const char *value, Color color, int lines, float size = 22.0f) {
        y = ui::paragraph(list, fonts.regular, value, x, y, size, width, size + 9.0f, color, lines);
    };
    // Like words, but the lines level with a block on the right stop short of it.
    const auto beside = [&](const char *value, float clear_x, float clear_bottom, float size)
    {
        const float step = size + 9.0f;
        const gfx::Font &font = *fonts.regular.font;
        std::vector<std::string> lines = font.wrap(value, size, clear_x - x);
        std::size_t level = 0;
        while (level < lines.size() &&
               y + step * static_cast<float>(level) - size * 0.8f < clear_bottom)
            ++level;
        std::string rest;
        for (std::size_t i = level; i < lines.size(); ++i)
            rest += (rest.empty() ? "" : " ") + lines[i];
        lines.resize(level);
        if (!rest.empty())
            for (std::string &line : font.wrap(rest, size, width))
                lines.push_back(std::move(line));
        for (const std::string &line : lines)
        {
            ui::text(list, fonts.regular, line, x, y, size, theme.text);
            y += step;
        }
    };
    const auto rule = [&]()
    {
        list.rounded_rect({x, y - 6.0f, width, 1.0f}, 0.0f, rule_color);
        y += 32.0f;
    };

    // ---- who made it, and whose work it stands on ----
    list.push_opacity(tween::stagger(page_age_, 1, 0.06f, 0.45f));
    draw_glass(canvas, theme, kCreditsPanel, 26.0f);
    x = kCreditsPanel.x + 40.0f;
    width = kCreditsPanel.w - 80.0f;
    y = kCreditsPanel.y + 56.0f;
    ui::text(list, fonts.semibold, tr("PROJECT CREDITS"), x, y, 16.0f, tone::accent_text,
             gfx::Align::left, 3.0f);
    // The mark, name and version sit top right, level with the kicker; the
    // paragraph starts beside them and widens once past.
    const float right = x + width;
    const float name_left = right - paint.heading_width("ProsperoTV", 40.0f);
    draw_mark(list, name_left - 54.0f, y + 20.0f, 68.0f);
    paint.heading("ProsperoTV", right, y + 20.0f, 40.0f, gfx::Align::right);
    ui::text(list, fonts.mono, locale::fill(tr("Version %s"), {version_}), right, y + 54.0f, 20.0f,
             theme.text_muted, gfx::Align::right);
    const float clear_x = name_left - 116.0f;
    const float clear_bottom = y + 62.0f;
    y += 36.0f;
    beside(tr("Live television for PS5 homebrew, brought to you by BlackBearReloaded and carried "
              "on by ThatGuyKalvin. Unofficial, and free software under the GNU General Public "
              "License, version 3 or later."),
           clear_x, clear_bottom, 23.0f);
    rule();
    kicker(tr("THANKS"));
    words(tr("Thanks to Bastian-R-dotcom for testing and feedback, to the whole PS5 homebrew "
             "community, and to every developer whose tools and libraries make ProsperoTV "
             "possible."),
          theme.text, 3);
    y += 20.0f;
    kicker(tr("COLLABORATORS"));
    words(tr("Cold (JMUtechnologies): testing, feedback and features from day one."), theme.text, 2);
    ui::text(list, fonts.regular, tr("Menu sound effects made with ElevenLabs."), x,
             kCreditsPanel.y + kCreditsPanel.h - 36.0f, 19.0f, theme.text_muted);
    list.pop_opacity();

    // ---- how channels get here ----
    const float in = tween::stagger(page_age_, 2, 0.06f, 0.45f);
    list.push_opacity(in);
    list.push_transform(1.0f, 0.0f, 0.0f, reduced ? 0.0f : 24.0f * (1.0f - in), 0.0f);
    draw_glass(canvas, theme, kGuidePanel, 26.0f);
    x = kGuidePanel.x + 40.0f;
    width = kGuidePanel.w - 80.0f;
    y = kGuidePanel.y + 56.0f;
    ui::text(list, fonts.semibold, tr("GETTING STARTED"), x, y, 16.0f, tone::accent_text,
             gfx::Align::left, 3.0f);
    paint.heading(tr("Sources for your TV"), x - 2.0f, y + 66.0f, 40.0f);
    y += 126.0f;
    const float column = x + 150.0f;
    const auto way = [&](const char *label, const char *value)
    {
        ui::text(list, fonts.semibold, label, x, y, 16.0f, theme.text_muted, gfx::Align::left,
                 2.0f);
        ui::text(list, fonts.regular, fonts.regular.font->fit(value, 22.0f, x + width - column),
                 column, y, 22.0f, theme.text);
        y += 46.0f;
    };
    way(tr("PLAYLIST"), tr("Any M3U playlist, by its web address"));
    way(tr("ACCOUNT"), tr("An Xtream Codes account from your provider"));
    y -= 6.0f;
    words(tr("Choose and set them up on the Sources tab."), theme.text_muted, 1, 21.0f);
    rule();
    kicker(tr("PLAYBACK"));
    words(
        tr("H.264, HEVC and VP9 video, up to 4K, through the console's own decoder. When a channel "
           "lists several addresses they are tried in turn."),
        theme.text, 3);
    rule();
    kicker(tr("GOOD TO KNOW"));
    words(tr("ProsperoTV hosts no streams of its own: every channel plays from the address its "
             "playlist gives, and channels come and go without notice. Your sources, favorites and "
             "recent channels stay on this console."),
          theme.text, 4);
    list.pop_transform();
    list.pop_opacity();
}

App::TuningBar App::tuning_bar()
{
    return {kTuningBar, tone::accent, kTuningStart};
}

void App::draw_tuning(Frame &frame, const std::string &channel_id, float t,
                      float preview_fill) const
{
    draw(frame, false);
    const ui::Theme &theme = shared_.theme;
    const ui::Fonts &fonts = shared_.fonts;
    const std::optional<iptv::ChannelView> channel = shared_.model.find(channel_id);
    ui::Canvas over{frame.overlay, fonts, glass_texture_, shared_.clock};
    gfx::DrawList &list = frame.overlay;
    const float in = tween::clamp01(t);
    const float eased = in * in * (3.0f - 2.0f * in);
    const bool reduced = shared_.settings.reduced_motion;

    list.push_opacity(eased);
    // The menu goes behind frosted glass, then into the dark.
    // A little larger than the screen: its hairline of light stays outside.
    draw_glass(over, theme, {-8.0f, -8.0f, kWidth + 16.0f, kHeight + 16.0f}, 0.0f);
    list.rounded_rect({0.0f, 0.0f, kWidth, kHeight}, 0.0f, tone::night.with_alpha(0.64f));

    // The channel's picture, lit in its own colour, settling into place.
    const Color accent = channel ? art_colors(channel->id).accent : tone::ember;
    const float lift = reduced ? 0.0f : 18.0f * (1.0f - eased);
    const float scale = reduced ? 1.0f : 0.94f + 0.06f * eased;
    const Rect set = tv_body(kTuningArt);
    list.glow(set.inset(-40.0f), theme.radius_card + 40.0f, 240.0f, accent.with_alpha(0.28f));
    list.push_transform(scale, kTuningArt.cx(), kTuningArt.cy(), 0.0f, lift);
    list.shadow({set.x, set.y + 28.0f, set.w, set.h}, theme.radius_card, 60.0f,
                tone::black.with_alpha(0.55f));
    if (channel)
    {
        auto art = art_view(shared_, channel->tvg_logo, ArtRole::logo);
        const std::string name = shown_name(fonts, *channel);
        art.title = name;
        art.face = &face_for(fonts, fonts.semibold, name);
        draw_tv_set(list, shared_, kTuningArt, theme.radius_card, art_colors(channel->id), art);
    }
    list.pop_transform();

    // What is opening.
    const float cx = kWidth * 0.5f;
    ui::text(list, fonts.semibold, tr("TUNING IN"), cx, 662.0f + lift * 0.5f, 18.0f,
             tone::accent_text, gfx::Align::center, 5.0f);
    if (channel)
    {
        const std::string name = shown_name(fonts, *channel);
        const ui::FontRef &face = title_face(fonts, name);
        const float size = face.measure(name, 60.0f) <= 1300.0f ? 60.0f : 46.0f;
        ui::text(list, face, face.font->fit(name, size, 1300.0f), cx, 740.0f + lift * 0.5f, size,
                 theme.text, gfx::Align::center);
        std::string line = readable(fonts.regular, place_text(*channel));
        const std::string picture = resolution_label(*channel);
        if (!picture.empty())
            line += "  \xC2\xB7  " + picture;
        ui::text(list, fonts.regular, fonts.regular.font->fit(line, 25.0f, 1300.0f), cx,
                 788.0f + lift * 0.5f, 25.0f, theme.text_muted, gfx::Align::center);
    }

    // The bar: its track here; the player fills it (in tone::accent) while the
    // channel opens.
    const float radius = kTuningBar.h * 0.5f;
    list.rounded_rect(kTuningBar, radius, kWhite.with_alpha(0.14f));
    if (preview_fill > 0.0f)
        list.rounded_rect({kTuningBar.x, kTuningBar.y,
                           std::max(kTuningBar.h, kTuningBar.w * tween::clamp01(preview_fill)),
                           kTuningBar.h},
                          radius, tone::accent);
    list.pop_opacity();
    frame.glass = true;
    apply_appearance(frame, shared_.settings);
}

bool App::fill_hints(widgets::HintBar &bar) const
{
    // A decision says how to answer it; one button says it all, and so do the waits and the
    // intro.
    if (message_dialog_.is_open())
        if (const auto shown = shared_.messages.blocking(); shown && shown->verbs.size() > 1)
        {
            bar.add(ui::Button::cross, tr("Choose"));
            bar.add(ui::Button::circle, tr("Cancel"));
            return true;
        }
    if (intro_ >= 0.0f || storage_busy_ || storage_wanted_ != StorageAction::none ||
        message_dialog_.is_open() || failure_.is_open() || storage_dialog_.is_open())
        return true;
    if (pairing_open_)
    {
        if (pair_code_.empty())
            bar.add(ui::Button::cross, tr("New code"));
        bar.add(ui::Button::circle, tr("Close"));
        return true;
    }
    // The top layer's, never the screen's under it.
    if (share_sheet_.is_open())
        share_sheet_.hints(bar);
    else if (form_sheet_.is_open())
        form_sheet_.hints(bar);
    else if (update_.is_open())
        update_.hints(bar);
    else if (guide_sheet_.is_open())
        guide_sheet_.hints(bar);
    else if (library_sheet_.is_open())
        library_sheet_.hints(bar);
    else if (search_.is_open())
        search_.hints(bar);
    else
    {
        fill_screen_hints(bar);
        // The Version menu is a layer: its bar goes over its scrim.
        return tabs_.active() == kVod && vod_.versions_open();
    }
    return true;
}

void App::fill_screen_hints(widgets::HintBar &bar) const
{
    ui::Hint hints[8];
    int count = 0;
    if (search_focused_)
        hints[count++] = {ui::Button::cross, tr("Search")};
    else if (tabs_focused_)
    {
        hints[count++] = {ui::Button::dpad, tr("Switch tab")};
        if (screen_takes_focus())
            hints[count++] = {ui::Button::cross, tr("Open")};
        hints[count++] = {ui::Button::triangle, tr("Search")};
    }
    else
    {
        switch (tabs_.active())
        {
        case kHome:
            if (home_.no_source())
                hints[count++] = {ui::Button::cross, tr("Add source")};
            else if (home_.no_list())
            {
                if (const auto state = home_.list_state();
                    state.empty.action == widgets::EmptyAction::try_again)
                    hints[count++] = {ui::Button::cross, shared_.model.channels_cancelled()
                                                             ? tr("Refresh")
                                                             : tr("Try again")};
            }
            else if (!home_.waiting())
            {
                hints[count++] = {ui::Button::cross,
                                  home_.column_empty() ? tr("Browse Live TV") : tr("Watch")};
                hints[count++] = {ui::Button::dpad, tr("Choose")};
            }
            hints[count++] = {ui::Button::triangle, tr("Search")};
            break;
        case kLive:
        case kFavorites:
            count = browse_.hints(hints, 5);
            if (browse_.on_letters() || !shared_.model.has_catalog())
                break; // categories and multiview need a list
            hints[count++] = {ui::Button::touchpad,
                              tabs_.active() == kFavorites ? tr("Folders") : tr("Categories")};
            hints[count++] = {ui::Button::left_stick,
                              multiview_.pinned()     ? tr("Close picture in picture")
                              : multiview_.choosing() ? tr("Back to multiview")
                                                      : tr("Multiview")};
            break;
        case kSources:
            count = sources_.hints(hints, 6);
            break;
        case kVod:
            count = vod_.hints(hints, 6);
            break;
        case kSettings:
            if (form_.uses_horizontal())
                hints[count++] = {ui::Button::dpad, tr("Change")};
            else
                hints[count++] = {ui::Button::cross, tr("Choose")};
            break;
        default:
            break;
        }
    }
    const bool own_hints =
        tabs_focused_ || letters_open() || (tabs_.active() == kSources && sources_.owns_input());
    // Refresh acts on a source with a list and no refresh running; otherwise the inline state
    // has the one button.
    const Model &model = shared_.model;
    // A row whose Cross already says Refresh needs no second one.
    const bool cross_refreshes = std::any_of(hints, hints + count, [](const ui::Hint &hint)
                                             { return hint.button == ui::Button::cross &&
                                                      std::string_view(hint.label) == tr("Refresh"); });
    if (!own_hints && !cross_refreshes && tabs_.active() < kSettings && tabs_.active() != kVod &&
        (tabs_.active() == kSources ||
         (model.has_catalog() && !model.refreshing() && model.is_set_up(model.active_source()))))
        hints[count++] = {ui::Button::options, tr("Refresh")};
    // Six at most: Page gives way first (the tabs' cue shows it), then Refresh (Options still
    // refreshes, and Sources says it). Circle is never left out.
    for (const ui::Button gives_way : {ui::Button::l2, ui::Button::options})
        for (int i = 0; i < count && count > widgets::HintBar::kMost; ++i)
            if (hints[i].button == gives_way)
            {
                std::move(hints + i + 1, hints + count, hints + i);
                --count;
                break;
            }
    for (int i = 0; i < count; ++i)
        bar.add(hints[i].button, hints[i].label, hints[i].second);
}

float App::draw_hints(ui::Canvas &canvas, const widgets::HintBar &bar) const
{
    return bar.draw(canvas.list, canvas.fonts, kWidth - kMargin, kWidth - 2.0f * kMargin,
                    shared_.settings.larger_text);
}

void App::draw_status_line(ui::Canvas &canvas) const
{
    if (!remote_hint_.empty())
        ui::text(canvas.list, canvas.fonts.regular, remote_hint_, kMargin, 1062.0f, 20.0f,
                 shared_.theme.text_muted);
    // While the diagnostic log is on, every screen says so: it is easy to
    // forget, and whoever looks at a picture of the screen should know too.
    if (diag::enabled())
    {
        const char *kSign = tr("Diagnostic log on");
        const float sign = canvas.fonts.semibold.measure(kSign, 20.0f);
        const float right = kWidth - kMargin;
        canvas.list.circle(right - sign - 16.0f, 1055.0f, 5.0f, tone::ember);
        ui::text(canvas.list, canvas.fonts.semibold, kSign, right, 1062.0f, 20.0f,
                 tone::accent_text, gfx::Align::right);
    }
}

void App::draw(Frame &frame, bool themed) const
{
    frame.reset();
    gfx::ScopedRtl scene_direction(frame.scene, interface_rtl() ? kWidth : 0);
    gfx::ScopedRtl overlay_direction(frame.overlay, interface_rtl() ? kWidth : 0);
    frame.glass_texture = glass_texture_;
    if (sleeping_)
    {
        frame.scene.rounded_rect({0, 0, kWidth, kHeight}, 0, tone::black);
        return;
    }
    frame.backdrop = dusk_sky(lean_.value(), lean_dark_.value(), lean_amount_.value, drift_ * 0.6f);

    // The screens: nothing here frosts anything, so no blurred copy is needed.
    ui::Canvas canvas{frame.scene, shared_.fonts, 0, shared_.clock};
    float hints_width = 0.0f;
    widgets::HintBar bar;
    const bool layer_hints = fill_hints(bar);
    if (multiview_.is_open())
        multiview_.draw(canvas);
    else
    {
        draw_header(canvas);
        switch (tabs_.active())
        {
        case kHome:
            home_.draw(canvas);
            break;
        case kLive:
        case kFavorites:
            browse_.draw(canvas);
            break;
        case kSources:
            sources_.draw(canvas);
            break;
        case kVod:
            vod_.draw(canvas);
            break;
        case kSettings:
            draw_settings(canvas);
            break;
        default:
            draw_about(canvas);
            break;
        }
        if (!layer_hints)
            hints_width = draw_hints(canvas, bar);
        else // the layer's bar, drawn over it later, keeps the corner clear too
            hints_width = bar.measure(canvas.fonts, kWidth - 2.0f * kMargin,
                                      shared_.settings.larger_text);
        draw_status_line(canvas);
    }
    // Over every screen, detail pages too; the player (multiview) has none.
    if (!multiview_.is_open())
        draw_corner(canvas, hints_width);

    // What floats: glass over the screens.
    ui::Canvas over{frame.overlay, shared_.fonts, glass_texture_, shared_.clock};
    if (tabs_.active() == kVod && !multiview_.is_open())
        vod_.draw_layers(over);
    search_.draw(over);
    library_sheet_.draw(over);
    guide_sheet_.draw(over);
    multiview_.draw_picture_in_picture(over);
    failure_.draw(over);
    update_.draw(over);
    storage_dialog_.draw(over);
    form_sheet_.draw(over);
    share_sheet_.draw(over);
    message_dialog_.draw(over); // an Unlock may come over the sharing sheet
    if (storage_wanted_ != StorageAction::none)
    {
        over.list.rounded_rect({0, 0, kWidth, kHeight}, 0, tone::night.with_alpha(0.94f));
        ui::text(over.list, over.fonts.semibold, tr("Looking for USB drives…"), kWidth / 2, 490, 40,
                 shared_.theme.text, gfx::Align::center);
        ui::text(over.list, over.fonts.regular, tr("Press Circle to cancel."), kWidth / 2, 555, 26,
                 shared_.theme.text_muted, gfx::Align::center);
        over.list.arc(kWidth / 2, 635, 22, 4, shared_.clock * 4, 2.2f, tone::accent);
    }
    if (storage_busy_)
    {
        over.list.rounded_rect({0, 0, kWidth, kHeight}, 0, tone::night.with_alpha(0.94f));
        ui::text(over.list, over.fonts.semibold,
                 storage_action_ == StorageAction::share_import
                     ? tr("Importing shared sources and favorites…")
                     : tr("Working with the USB drive…"),
                 kWidth / 2, 490, 40, shared_.theme.text, gfx::Align::center);
        ui::text(over.list, over.fonts.regular,
                 storage_waiting_ ? tr("Waiting for the previous download to stop")
                 : storage_action_ == StorageAction::share_import
                     ? tr("Keep ProsperoTV open until this finishes.")
                     : tr("Keep the drive connected until this finishes."),
                 kWidth / 2, 555, 26, shared_.theme.text_muted, gfx::Align::center);
        over.list.arc(kWidth / 2, 635, 22, 4, shared_.clock * 4, 2.2f, tone::accent);
    }
    if (pairing_open_)
        draw_pairing(over);
    // Over the layers: one bar, the top layer's.
    if (layer_hints && !multiview_.is_open())
        draw_hints(over, bar);
    // Last: a toast is never behind a sheet.
    if (const auto toast = shared_.messages.toast())
        widgets::draw_toast(over.list, over.fonts, *toast, shared_.settings.reduced_motion);
    frame.glass = !frame.overlay.empty();
    if (intro_ >= 0.0f)
        draw_intro(over);
    if (themed)
        apply_appearance(frame, shared_.settings);
}

void App::draw_intro(ui::Canvas &canvas) const
{
    gfx::DrawList &list = canvas.list;
    const float t = intro_;
    const float arrive = tween::cubic_out(tween::inverse_lerp(0.0f, kIntroArrive, t));
    const float line = tween::cubic_out(tween::inverse_lerp(kIntroArrive, kIntroLine, t));
    const float open = tween::cubic_out(tween::inverse_lerp(kIntroLine, kIntroOpen, t));
    const float mark =
        tween::smoothstep(tween::inverse_lerp(kIntroOpen - 0.05f, kIntroOpen + 0.4f, t));
    const float dive = tween::cubic_in_out(tween::inverse_lerp(kIntroHold, kIntroEnd, t));

    // The room is dark until the view is through the glass.
    const float dark = 1.0f - tween::smoothstep(tween::inverse_lerp(0.35f, 0.9f, dive));
    list.rounded_rect({-8.0f, -8.0f, kWidth + 16.0f, kHeight + 16.0f}, 0.0f,
                      tone::intro_room.with_alpha(dark));

    // Where the screen is before the set is drawn, so the view can aim at it.
    const Rect body = tv_body(kIntroSet);
    const float bezel = body.h * 0.075f;
    const Rect glass{body.x + bezel, body.y + bezel, body.w - 2.0f * bezel - body.w * 0.135f,
                     body.h - 2.0f * bezel};
    // Into the screen: it grows until it is the whole view, and gives way.
    const float full = std::max(kWidth / glass.w, kHeight / glass.h) * 1.12f;
    const float scale = std::pow(full, dive);
    const float settle = 0.96f + 0.04f * arrive;
    list.push_opacity(arrive * (1.0f - tween::smoothstep(tween::inverse_lerp(0.5f, 1.0f, dive))));
    list.push_transform(scale * settle, glass.cx(), glass.cy(), (kWidth * 0.5f - glass.cx()) * dive,
                        (kHeight * 0.5f - glass.cy()) * dive + 14.0f * (1.0f - arrive));

    // The light the picture throws on the room.
    list.glow(body.inset(-30.0f), 60.0f, 260.0f, tone::ember.with_alpha(0.26f * open));
    list.shadow({body.x, body.y + 30.0f, body.w, body.h}, 40.0f, 70.0f,
                tone::black.with_alpha(0.6f));
    const ArtColors wood{tone::intro_wood[0], tone::intro_wood[1],
                         gfx::mix(tone::ember, tone::intro_wood[2], 1.0f - open)};
    const Rect screen = draw_tv_shell(list, kIntroSet, 44.0f, wood);
    const float corner = screen.h * 0.13f;

    // Off: dark glass. Then a line of light across it, which opens.
    list.rounded_rect(screen, corner, tone::intro_glass);
    if (line > 0.0f)
    {
        const float lit_w = screen.w * (open > 0.0f ? 1.0f : 0.06f + 0.94f * line);
        const float lit_h = tween::lerp(5.0f, screen.h, open);
        const Rect lit{screen.cx() - lit_w * 0.5f, screen.cy() - lit_h * 0.5f, lit_w, lit_h};
        list.push_clip(lit);
        list.gradient_rect(screen, corner, tone::intro_glass_lit, tone::wine);
        // The picture: the app's mark and name, as a station's card.
        list.push_opacity(mark);
        list.circle(screen.cx(), screen.cy() - 26.0f, 150.0f, kWhite.with_alpha(0.06f));
        draw_mark(list, screen.cx(), screen.cy() - 34.0f, 132.0f);
        ui::text(list, shared_.fonts.display, "ProsperoTV", screen.cx(), screen.cy() + 96.0f, 54.0f,
                 kWhite.with_alpha(0.96f), gfx::Align::center);
        list.pop_opacity();
        // The tube warming up: white first, then the colour comes through.
        list.rounded_rect(screen, corner, kWhite.with_alpha(0.92f * (1.0f - open)));
        list.pop_clip();
        list.glow(lit, std::min(corner, lit.h * 0.5f), 36.0f,
                  kWhite.with_alpha(0.5f * (1.0f - open) * line));
    }
    list.gradient_rect({screen.x, screen.y, screen.w, screen.h * 0.46f}, corner,
                       kWhite.with_alpha(0.10f), kWhite.with_alpha(0.0f));
    list.bordered_rect(screen, corner, kClear, 2.0f, kWhite.with_alpha(0.16f));
    list.pop_transform();
    list.pop_opacity();
}

} // namespace ptv
