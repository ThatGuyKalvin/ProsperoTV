// ProsperoTV - One messaging system: the corner, toasts, field messages, dialogs and notes.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/notice_routes.hpp"
#include "tv/widgets/corner.hpp"
#include "tv/widgets/dialog_view.hpp"
#include "tv/widgets/empty_state.hpp"
#include "tv/widgets/field_message.hpp"
#include "tv/widgets/inline_message.hpp"
#include "tv/widgets/progress.hpp"
#include "tv/widgets/toast.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace ptv
{

struct Notice;            // model.hpp
struct SourcesHealthView; // model.hpp

// One slot, highest priority first.
enum class Corner : std::uint8_t
{
    none,
    refreshing,
    refresh_failed,
    offline,
};

// What a USB backup, restore, import or report came to: a code across the menu's restart.
enum class StorageResult : std::uint8_t
{
    none,
    backed_up,
    restored,
    imported,
    report_saved,
    failed,
};
struct StorageOutcome
{
    StorageResult result = StorageResult::none;
    std::string error; // StorageResult::failed: the reason's key
};

// Kept in UiSession: it outlives each App, so an acknowledgement survives playback.
struct MessageState
{
    std::uint64_t now_ms = 0;
    // The corner.
    Corner wanted = Corner::none;
    std::uint64_t wanted_ms = 0;
    Corner shown = Corner::none;
    std::uint64_t shown_ms = 0;
    std::uint32_t finished = 0;  // the Model's count already taken in
    bool problem = false;        // a failed refresh not yet seen on Sources
    // The toast: one at a time.
    ToastCode toast = ToastCode::count;
    std::string toast_object;
    std::uint64_t toast_ms = 0;
    bool toast_pending = false; // stamped by the next update: the clock may be a playback old
    std::uint32_t toast_serial = 0;
    // Dialogs, one at a time, oldest first.
    std::deque<widgets::DialogView> dialogs;
    std::uint32_t dialog_serial = 0;
    // The one field with a message.
    FieldId field = FieldId::none;
    widgets::FieldMessage field_message;
    // Notes on Sources, worded: on their source's row, or beside the title (source 0).
    struct Note
    {
        std::int64_t source = 0;
        NoticeCode code = NoticeCode::text;
        std::string text;
    };
    std::vector<Note> notes;
    std::uint32_t notes_serial = 0;
    // A newer version the app cannot install itself: said on About.
    std::string update_version;
    bool update_seen = false;

    // A new Model (after a restore): its counts start again, its items are gone.
    void reset();
};

enum class ListKind : std::uint8_t
{
    channels,
    movies,
    series,
    episodes,
};

// What a list's screen knows, for inline_for().
struct ListState
{
    ListKind kind = ListKind::channels;
    std::string source; // the shown source's name
    bool any_source = true;
    bool all_off = false;
    bool has_list = false; // a list is in, maybe empty
    std::optional<std::uint64_t> loading_since; // the Model's start time of the list's job, ms
    bool downloading = false; // the wait is a download, which Cancel stops; a saved list's read is not
    bool cancelled = false;   // the viewer stopped the download, and nothing came before
    bool source_has_none = false; // the list came, and the source has none of this kind
    bool items = false;           // something to show
    std::string query;            // the search text
    bool filtered = false;        // chips, categories or filters narrow it
    bool favorites = false;       // the Favorites list
    bool watched = false;         // Recent or Most watched
    bool kids_only = false;       // parental rules: kids-only mode
    bool hidden = false;          // parental rules: categories hidden or locked
    bool viewer_hidden = false;   // categories the viewer hid (Library), no parental rule
    std::uint64_t so_far = 0;     // items read so far, held by the screen (ProgressHold)
    bool cancel_focused = true;
};

// What stands in place of a list.
struct InlineState
{
    enum class Show : std::uint8_t
    {
        list,     // the list itself
        nothing,  // a wait under 1 s
        skeleton, // 1-10 s
        progress, // past 10 s: the bar and Cancel
        empty,    // one of the five
    };
    Show show = Show::list;
    widgets::EmptyView empty;
    widgets::ProgressView progress;
};

// The per-frame view over MessageState.
class Messages
{
  public:
    static constexpr std::uint64_t kCornerDelayMs = 1000;
    static constexpr std::uint64_t kCornerHoldMs = 1000;
    static constexpr std::uint64_t kToastMs = 7000;
    static constexpr std::size_t kMaxDialogs = 4;

    explicit Messages(MessageState &state) : state_(state)
    {
    }

    void update(const SourcesHealthView &health, std::uint64_t now_ms);
    // 1 s before it shows, at least 1 s once shown; offline > failed > refreshing.
    Corner corner() const
    {
        return state_.shown;
    }
    std::optional<widgets::CornerView> corner_view() const;
    // Problems are seen: the corner clears until the next failed refresh.
    void sources_opened();

    // The viewer's own action; a new one replaces the old.
    void confirm(ToastCode code, std::string object = {});
    std::optional<widgets::ToastView> toast() const;
    std::uint32_t toast_serial() const
    {
        return state_.toast_serial;
    }

    // NoticeRoutes picks the pattern; returns it, for the log.
    Pattern route(const Notice &notice);
    // A failure the interface itself raised, already worded: a title and a sentence.
    void block(widgets::DialogView view);
    void block(std::string title, std::string body);
    std::optional<widgets::DialogView> blocking() const;
    // The front dialog was answered or closed.
    void answered();
    // A channel that would not open: locked (Unlock, Back) or unavailable (Back).
    void unplayable(bool locked, const char *limit = nullptr);
    // Parental controls were unlocked: an Unlock dialog has nothing left to do.
    void drop_unlock();
    // A programme's dialog goes once it has ended or its source is no longer in use.
    void expire(std::int64_t now_unix, std::int64_t source);

    std::optional<widgets::FieldMessage> field(FieldId id) const;
    // Set, or cleared with nullopt (the field changed).
    void set_field(FieldId id, std::optional<widgets::FieldMessage> message);

    void storage_done(const StorageOutcome &outcome);

    // Beside the Sources title (0), or on a source's row.
    std::vector<std::string> sources_notes(std::int64_t source = 0) const;
    std::uint32_t notes_serial() const
    {
        return state_.notes_serial;
    }

    void offer_update(std::string version);
    const std::string &update_version() const
    {
        return state_.update_version;
    }
    // A dot on About until it is opened for this version.
    bool update_unseen() const
    {
        return !state_.update_version.empty() && !state_.update_seen;
    }
    void about_opened()
    {
        state_.update_seen = true;
    }

    // Never an empty state while the list's job runs; past 10 s the bar, named by its object.
    InlineState inline_for(const ListState &list) const;
    // "Home server's movies aren't in yet": one line above results that are not final.
    static widgets::InlineMessage partial(ListKind kind, const std::string &source);
    std::uint64_t now_ms() const
    {
        return state_.now_ms;
    }

    // The English keys: for the tests.
    static const char *toast_key(ToastCode code);
    static const char *corner_key(Corner corner);
    // Every word the corner can show, in the interface language.
    static std::vector<std::string> corner_words();

  private:
    MessageState &state_;
};

} // namespace ptv
