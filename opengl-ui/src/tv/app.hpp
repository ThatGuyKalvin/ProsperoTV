// ProsperoTV - The interface: tabs, the screens, and everything that floats.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/browse_screen.hpp"
#include "tv/search_sheet.hpp"
#include "tv/shared.hpp"
#include "tv/sources_screen.hpp"
#include "tv/update_sheet.hpp"
#include "tv/library_sheet.hpp"
#include "tv/guide_sheet.hpp"
#include "tv/vod_screen.hpp"
#include "tv/home_screen.hpp"
#include "tv/backup.hpp"
#include "tv/multiview.hpp"
#include "tv/share_sheet.hpp"
#include "tv/form_sheet.hpp"
#include "tv/text_input.hpp"
#include "tv/widgets/field_message.hpp"
#include "tv/widgets/keyboard.hpp"
#include "tv/widgets/sheet.hpp"
#include "ui/components/dialog.hpp"
#include "ui/components/form.hpp"
#include "ui/components/tabs.hpp"

#include <string>
#include <utility>

namespace ptv
{

// The whole menu as one object: the frame loop gives it the controller and
// the elapsed time, it gives back a frame to draw and the sounds to play.
// It is made when the menu opens and thrown away when a channel starts; what
// must outlive that (the catalog, the filters, where the focus was) is in the
// Model it is given.
class App
{
  public:
    // glass_texture is the renderer's blurred copy of the frame (panels frost
    // it); version is shown on the About tab. session outlives the App.
    App(Model &model, UiSession &session, const ui::Fonts &fonts, std::uint32_t glass_texture,
        const Settings &settings, std::string version);
    ~App();

    void update(const InputFrame &input, float dt, ui::Feedback &feedback);
    // The session's art uploads through these until ~App suspends it.
    void resume_art(ArtService::Upload upload, ArtService::Release release)
    {
        shared_.art.resume(std::move(upload), std::move(release), &shared_.model.jobs());
    }
    void configure_preview(LivePreview::Upload upload, ArtService::Release release)
    {
        shared_.preview.configure(
            upload, release, false, [this] { return shared_.model.viewing_tick(true); },
            &shared_.model.jobs());
        multiview_.configure(std::move(upload), std::move(release));
    }
    void stop_preview()
    {
        shared_.preview.clear();
        multiview_.stop();
        (void)shared_.model.viewing_tick(false);
    }
    bool keyboard_ready() const
    {
        return text_.ready();
    }
    // The menu gives way (a portal channel tunes): whoever asked hears it was cancelled.
    void close_keyboard()
    {
        text_.cancel_all();
    }
    bool text_pending() const
    {
        return text_.text_pending();
    }
    bool screensaver_active() const
    {
        return sleeping_;
    }
    bool accepts_remote_search() const;
    bool remote_search(const char *query);
    void set_volume(int volume);
    void set_audio_normalization(int preset);
    void set_audio_surround(bool enabled);
    void set_stats_line(bool always);
    void set_pairing_info(std::string url, std::string code, unsigned seconds, unsigned phones);
    bool pairing_open() const
    {
        return pairing_open_;
    }
    void phone_connected();
    bool take_pair_phone_requested()
    {
        return std::exchange(pair_requested_, false);
    }
    bool take_forget_phones_requested()
    {
        return std::exchange(forget_requested_, false);
    }
    // Messages from outside the App (the console's loop): a confirmation, or a failure the
    // viewer must know about, already worded.
    void confirm(ToastCode code)
    {
        shared_.messages.confirm(code);
    }
    void blocking_notice(std::string title, std::string body);
    // A USB operation ended, across the menu's restart.
    void storage_done(const StorageOutcome &outcome)
    {
        shared_.messages.storage_done(outcome);
    }
    void set_profile_name(std::string name);
    StorageRequest take_storage_request()
    {
        return std::exchange(storage_request_, {});
    }
    bool storage_busy() const
    {
        return storage_busy_;
    }
    // While the Model's jobs end before a backup or restore: Back gives it up.
    void set_storage_waiting(bool waiting)
    {
        storage_waiting_ = waiting;
    }
    bool take_storage_cancelled()
    {
        return std::exchange(storage_cancelled_, false);
    }
    bool storage_open() const
    {
        return storage_dialog_.is_open() || share_sheet_.is_open();
    }
    // A sandboxed test title can supply its own fixture mount directory.
    void set_usb_root(std::string root)
    {
        usb_root_ = std::move(root);
    }
    void set_remote_hint(std::string hint)
    {
        remote_hint_ = std::move(hint);
    }
    // The opening, once per launch: an old television switches on, the view
    // goes into its screen and the app is there. Any button ends it; with
    // Reduce motion it is not played. Until it ends the controller is not read.
    void play_intro();
    bool intro_playing() const
    {
        return intro_ >= 0.0f;
    }
    // The opening at a moment of its own, in seconds (pictures made on a PC only).
    void set_intro_time(float seconds)
    {
        intro_ = seconds;
    }
    // Records the frame. It changes nothing: it may run more than once.
    void draw(Frame &frame, bool themed = true) const;

    // The screen a channel opens on. The menu gives way to it as t goes from
    // 0 to 1; its last picture, the bar still empty, is what the player keeps
    // on the television until the channel's first picture. preview_fill draws
    // the bar filled that far (pictures made on a PC only).
    void draw_tuning(Frame &frame, const std::string &channel_id, float t,
                     float preview_fill = 0.0f) const;
    struct TuningBar
    {
        Rect rect;   // in the 1920 x 1080 picture
        Color fill;  // what the player fills it with
        float start; // how full it is when the player takes over
    };
    static TuningBar tuning_bar();

    const Settings &settings() const
    {
        return shared_.settings;
    }
    // True once after the player changed a setting: time to save them.
    bool take_settings_changed();
    // True once a newer version is staged: the app must close itself now, so
    // its files can be replaced.
    bool wants_quit() const
    {
        return update_.wants_quit();
    }

    // ---- where the interface is, for tests ----
    int tab() const
    {
        return tabs_.active();
    }
    std::string settings_row() const
    {
        return form_.row_at(form_.focus()).label;
    }
    bool searching() const
    {
        return search_.is_open();
    }
    const SearchSheet &search_sheet() const
    {
        return search_;
    }
    // The one hint bar's hints: the top layer's (true), else the screen's.
    bool fill_hints(widgets::HintBar &bar) const;
    bool asking() const
    {
        return failure_.is_open();
    }
    const FormSheet &form_sheet() const
    {
        return form_sheet_;
    }
    const Messages &messages() const
    {
        return shared_.messages;
    }
    // Tests: Sources' rows as drawn, and whether a movie's page is open.
    const std::vector<ui::ListItem> &sources_rows() const
    {
        return sources_.rows();
    }
    bool vod_details_open() const
    {
        return vod_.details_open();
    }
    // The width the corner has in the header, past R1.
    float corner_width(const ui::Fonts &fonts) const;
    // Whether every corner word fits there; otherwise it rests at the start of the hint row.
    bool corner_in_header(const ui::Fonts &fonts) const;
    // A blocking message is on screen (the dialog pattern).
    bool message_open() const
    {
        return message_dialog_.is_open();
    }

    bool guide_open() const
    {
        return guide_sheet_.is_open();
    }
    const GuideSheet &guide_sheet() const
    {
        return guide_sheet_;
    }
    const UpdateSheet &update_sheet() const
    {
        return update_;
    }
    const SourcesScreen &sources_screen() const
    {
        return sources_;
    }
    std::string search_summary() const
    {
        return browse_.search_summary();
    }
    bool library_open() const
    {
        return library_sheet_.is_open();
    }
    const LibrarySheet &library_sheet() const
    {
        return library_sheet_;
    }
    const VodScreen &vod_screen() const
    {
        return vod_;
    }
    // Who holds the ring: the screen, or a sheet with nothing over it.
    bool screen_focused() const
    {
        return shared_.screen_focused;
    }
    bool sheet_focused() const
    {
        return shared_.sheet_focused;
    }
    const FocusPop &focus_pop() const
    {
        return shared_.focus_pop;
    }
    bool on_letters() const
    {
        return browsing() && browse_.on_letters();
    }
    bool tabs_focused() const
    {
        return tabs_focused_;
    }
    bool search_focused() const
    {
        return tabs_focused_ && search_focused_;
    }

  private:
    enum Tab : int
    {
        kHome,
        kLive,
        kVod,
        kFavorites,
        kSources,
        kSettings,
        kAbout,
        kTabCount,
    };

    // A letter jump is open over Live TV, Favorites or a list of movies or series.
    bool letters_open() const
    {
        return (browsing() && browse_.on_letters()) ||
               (tabs_.active() == kVod && vod_.on_letters());
    }
    bool browsing() const
    {
        return tabs_.active() == kLive || tabs_.active() == kFavorites;
    }
    void show_tab(int index, bool glide);
    void tab_changed();
    void refresh(ui::Feedback &feedback);
    void open_failure(ui::Feedback &feedback);
    void handle_screen(const InputFrame &input, ui::Feedback &feedback);
    bool screen_at_top() const;
    // False when the screen has nothing to focus (About, empty Favorites): the tab bar keeps it.
    bool screen_takes_focus() const;
    // The tab bar over an empty Favorites: Triangle searches from there.
    bool searchable_from_tabs() const;
    void focus_tabs(bool focused, ui::Feedback &feedback);
    void handle_tabs(const InputFrame &input, ui::Feedback &feedback);
    void open_search(ui::Feedback &feedback);
    void start_search(ui::Feedback &feedback); // on the type of the screen
    void apply_settings();
    void follow_channel(float dt);

    void draw_header(ui::Canvas &canvas) const;
    void draw_corner(ui::Canvas &canvas, float hints_width) const;
    void draw_settings(ui::Canvas &canvas) const;
    void draw_pairing(ui::Canvas &canvas) const;
    void draw_about(ui::Canvas &canvas) const;
    void fill_screen_hints(widgets::HintBar &bar) const;
    // The remote's hint and the diagnostic sign along the bottom.
    void draw_status_line(ui::Canvas &canvas) const;
    float draw_hints(ui::Canvas &canvas, const widgets::HintBar &bar) const; // the hints' width
    SearchType search_type() const;
    void draw_intro(ui::Canvas &canvas) const;
    void step(const InputFrame &input, float dt, ui::Feedback &feedback);
    void open_storage(StorageAction action);
    void storage_found(StorageAction action, ui::Feedback &feedback);
    void storage_question(ui::Feedback &feedback);

    float idle_seconds_ = 0;
    bool sleeping_ = false;
    Shared shared_;
    TextInput text_; // before every screen that asks it, so it goes after them
    Multiview multiview_;
    BrowseScreen browse_;
    SourcesScreen sources_;
    VodScreen vod_;
    HomeScreen home_;
    widgets::Keyboard keyboard_; // the on-screen one; search shows it
    SearchSheet search_;
    LibrarySheet library_sheet_;
    GuideSheet guide_sheet_;
    ShareSheet share_sheet_;
    ui::TabBar tabs_;
    ui::Form form_;
    ui::Dialog failure_;
    ui::Dialog storage_dialog_;
    // A source form resumed from its draft.
    FormSheet form_sheet_;
    void sync_form_field();
    // The front blocking message, one at a time, when nothing else is over the screen.
    ui::Dialog message_dialog_;
    void sync_messages(ui::Feedback &feedback);
    void answer_message(const widgets::DialogView &view, widgets::Verb verb,
                        ui::Feedback &feedback);
    std::uint32_t toast_heard_ = 0;
    std::uint32_t shown_dialog_ = 0;      // the serial of the message on screen
    std::uint64_t dialog_opened_ms_ = 0;  // when it opened
    static constexpr std::uint64_t kDialogHoldMs = 300;
    std::string usb_root_ = "/mnt";
    std::vector<std::string> usb_drives_;
    StorageAction storage_wanted_ = StorageAction::none;  // asked for; its scan runs
    std::uint64_t storage_scan_ = 0, storage_closes_ = 0; // its scan; Model::closes() then
    std::size_t usb_choice_ = 0;
    StorageAction storage_action_ = StorageAction::none;
    StorageRequest storage_request_;
    bool storage_busy_ = false, storage_waiting_ = false, storage_cancelled_ = false;
    UpdateSheet update_;

    std::uint32_t glass_texture_ = 0;
    std::string version_;
    std::string remote_hint_;
    std::string pair_url_, pair_code_;
    std::vector<bool> pair_qr_;
    int pair_qr_size_ = 0;
    unsigned pair_seconds_ = 0;
    bool pairing_open_ = false, pair_requested_ = false, forget_requested_ = false;
    widgets::Panel pairing_panel_;
    bool settings_changed_ = false;
    bool failure_seen_ = false;
    float page_age_ = 10.0f;      // seconds since the tab changed
    bool tabs_focused_ = false;
    // The tab bar took the focus only because the screen had nothing to hold it: an L1 or R1
    // onto a screen that has gives it back.
    bool tabs_forced_ = false;
    bool search_focused_ = false;
    tween::Spring search_focus_;
    int form_top_ = -1; // the settings form's first focusable row
    // The backdrop leans toward the colour of the channel in focus.
    ui::SpringColor lean_;
    ui::SpringColor lean_dark_;
    tween::Spring lean_amount_;
    float drift_ = 0.0f;
    float intro_ = -1.0f; // seconds into the opening; negative: not playing
};

} // namespace ptv
