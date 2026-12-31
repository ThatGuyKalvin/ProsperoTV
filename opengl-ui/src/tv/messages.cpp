// ProsperoTV - One messaging system.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/messages.hpp"

#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/model.hpp"
#include "tv/widgets/load_timer.hpp"

#include <algorithm>

namespace ptv
{
namespace
{
struct ToastKey
{
    ToastCode code;
    const char *english; // nullptr: the object is the line
};

// In ToastCode order. No full stop in any of them (Toast.NoFullStopInAnyLanguage).
constexpr ToastKey kToasts[] = {
    {ToastCode::added_favorite, "Added to Favorites"},
    {ToastCode::removed_favorite, "Removed from Favorites"},
    {ToastCode::source_removed, "Source removed"},
    {ToastCode::folder_deleted, "Folder deleted"},
    {ToastCode::reminder_set, "Reminder set"},
    {ToastCode::recording_scheduled, "Recording scheduled"},
    {ToastCode::recording_stopping, "Stopping recording"},
    {ToastCode::job_removed, "Program job removed"},
    {ToastCode::backup_saved, "Backup saved to USB"},
    {ToastCode::backup_restored, "Backup restored"},
    {ToastCode::imported, "Sources and favorites imported"},
    {ToastCode::report_saved, "Failure report saved to USB"},
    {ToastCode::parental_on, "Parental controls locked"},
    {ToastCode::parental_off, "Parental controls unlocked for this session"},
    {ToastCode::pin_saved, "Parent PIN saved; controls locked"},
    {ToastCode::sleep_timer_ended, "Sleep timer finished"},
    {ToastCode::now_using, nullptr},
    {ToastCode::list_updated, "Lists refreshed"},
    {ToastCode::search_cleared, "Search cleared"},
    {ToastCode::update_canceled, "Update canceled"},
    {ToastCode::phone_connected, "Phone connected"},
    {ToastCode::phones_forgotten, "Paired phones forgotten"},
};
static_assert(std::size(kToasts) == static_cast<std::size_t>(ToastCode::count));

constexpr bool toasts_in_order()
{
    for (std::size_t i = 0; i < std::size(kToasts); ++i)
        if (static_cast<std::size_t>(kToasts[i].code) != i)
            return false;
    return true;
}
static_assert(toasts_in_order());

constexpr std::size_t kMaxNotes = 3;

// Already on that source's row (the Model's row state): only the corner adds to them.
bool on_the_row(NoticeCode code)
{
    return code == NoticeCode::list_not_updated || code == NoticeCode::update_not_started;
}
// About the app's own files, not one source: beside the Sources title.
bool global_note(NoticeCode code)
{
    return code == NoticeCode::schedules_not_opened || code == NoticeCode::library_unreadable ||
           code == NoticeCode::import_failed;
}
bool only_back(const widgets::DialogView &view)
{
    return std::all_of(view.verbs.begin(), view.verbs.end(),
                       [](const widgets::DialogVerb &verb)
                       { return verb.verb == widgets::Verb::back; });
}
} // namespace

void MessageState::reset()
{
    wanted = shown = Corner::none;
    finished = 0;
    problem = false;
    dialogs.clear();
    field = FieldId::none;
    field_message = {};
    notes.clear();
    ++notes_serial;
}

const char *Messages::toast_key(ToastCode code)
{
    const auto index = static_cast<std::size_t>(code);
    return index < std::size(kToasts) ? kToasts[index].english : nullptr;
}

const char *Messages::corner_key(Corner corner)
{
    switch (corner)
    {
    case Corner::refreshing:
        return "Refreshing";
    case Corner::refresh_failed:
        return "Couldn't refresh";
    case Corner::offline:
        return "No internet";
    case Corner::none:
        break;
    }
    return nullptr;
}

void Messages::update(const SourcesHealthView &health, std::uint64_t now_ms)
{
    MessageState &s = state_;
    s.now_ms = now_ms;
    if (s.toast_pending)
    {
        s.toast_pending = false;
        s.toast_ms = now_ms;
    }
    // The last refresh to end says it: a success ends the trouble, however many failed before.
    if (health.finished != s.finished)
    {
        s.problem = health.failed;
        s.finished = health.finished;
    }
    Corner target = Corner::none;
    if (s.problem)
        target = health.offline ? Corner::offline : Corner::refresh_failed;
    else if (health.refreshing)
        target = Corner::refreshing;
    if (target != s.wanted)
    {
        s.wanted = target;
        s.wanted_ms = now_ms;
    }
    if (s.shown == s.wanted)
        return;
    // Once shown it stays a second; from nothing it waits a second, so short work never flashes.
    if (s.shown != Corner::none && now_ms - s.shown_ms < kCornerHoldMs)
        return;
    if (s.wanted != Corner::none && s.shown == Corner::none &&
        now_ms - s.wanted_ms < kCornerDelayMs)
        return;
    s.shown = s.wanted;
    s.shown_ms = now_ms;
}

std::vector<std::string> Messages::corner_words()
{
    std::vector<std::string> words;
    for (const Corner corner : {Corner::refreshing, Corner::refresh_failed, Corner::offline})
        words.push_back(tr(corner_key(corner)));
    return words;
}

std::optional<widgets::CornerView> Messages::corner_view() const
{
    if (state_.shown == Corner::none)
        return std::nullopt;
    return widgets::CornerView{tr(corner_key(state_.shown)), state_.shown != Corner::refreshing};
}

void Messages::sources_opened()
{
    state_.problem = false;
}

void Messages::confirm(ToastCode code, std::string object)
{
    if (code == ToastCode::count)
        return;
    state_.toast = code;
    state_.toast_object = std::move(object);
    state_.toast_ms = state_.now_ms;
    state_.toast_pending = true;
    ++state_.toast_serial;
}

std::optional<widgets::ToastView> Messages::toast() const
{
    const MessageState &s = state_;
    const auto age = s.toast_pending ? 0 : s.now_ms - s.toast_ms;
    if (s.toast == ToastCode::count || age >= kToastMs)
        return std::nullopt;
    widgets::ToastView view;
    if (const char *english = toast_key(s.toast))
    {
        view.text = tr(english);
        if (!s.toast_object.empty())
            view.object = locale::isolate(s.toast_object);
    }
    else
        view.text = s.toast_object;
    view.age = static_cast<float>(age) / 1000.0f;
    view.left = static_cast<float>(kToastMs - age) / 1000.0f;
    return view;
}

Pattern Messages::route(const Notice &notice)
{
    const NoticeRoute &route = notice_route(notice.code);
    const std::int64_t source = global_note(notice.code) ? 0 : notice.source;
    if (notice.code == NoticeCode::list_updated)
    {
        // A new list: the old one's notes go.
        std::erase_if(state_.notes, [&](const auto &note)
                      { return note.source == source && !global_note(note.code); });
        ++state_.notes_serial;
        // Not saved, it is no confirmation: the row says so (Model::source_row_state).
        if (notice.level != Level::ready)
            return Pattern::sources_row;
    }
    widgets::DialogView view = widgets::problem(notice.title, notice.body);
    view.verbs = {{tr("Back"), widgets::Verb::back}};
    view.source = notice.source;
    view.ends_unix = notice.ends_unix;
    view.job = notice.job;
    switch (route.pattern)
    {
    case Pattern::toast:
        if (route.only_asked && !notice.own)
            return Pattern::log_only; // a refresh the viewer did not ask for says nothing
        confirm(route.toast, route.toast == ToastCode::now_using ? notice.title : std::string{});
        break;
    case Pattern::field:
        set_field(route.field, widgets::FieldMessage{notice.title});
        break;
    case Pattern::dialog:
        block(std::move(view));
        break;
    case Pattern::dialog_watch:
        // Watch only for a channel the source in use has; it came by itself, so Back is focused.
        if (!notice.channel.empty())
        {
            view.verbs.insert(view.verbs.begin(), {tr("Watch"), widgets::Verb::watch});
            view.channel = notice.channel;
        }
        view.unprompted = true;
        view.focus = static_cast<unsigned>(view.verbs.size() - 1);
        block(std::move(view));
        break;
    case Pattern::dialog_choose:
        view.verbs.insert(view.verbs.begin(), {tr("Choose"), widgets::Verb::choose});
        view.unprompted = true;
        view.focus = 1;
        block(std::move(view));
        break;
    case Pattern::dialog_unlock:
        view.verbs.insert(view.verbs.begin(), {tr("Unlock"), widgets::Verb::unlock});
        block(std::move(view));
        break;
    case Pattern::sources_row:
        if (on_the_row(notice.code))
            break;
        std::erase_if(state_.notes, [&](const auto &note)
                      { return note.code == notice.code && note.source == source; });
        state_.notes.push_back({source, notice.code, notice.title});
        if (state_.notes.size() > kMaxNotes)
            state_.notes.erase(state_.notes.begin());
        ++state_.notes_serial;
        break;
    case Pattern::in_place:
    case Pattern::log_only:
    case Pattern::element_spinner:
        break;
    }
    return route.pattern;
}

void Messages::block(widgets::DialogView view)
{
    if (view.verbs.empty())
        view.verbs.push_back({tr("Back"), widgets::Verb::back});
    // A failure already waiting is said once.
    for (const auto &queued : state_.dialogs)
        if (queued.title == view.title && queued.body == view.body && queued.job == view.job)
            return;
    view.serial = ++state_.dialog_serial;
    state_.dialogs.push_back(std::move(view));
    // Past four the oldest that only closes goes; Watch, Choose and Unlock are never dropped.
    while (state_.dialogs.size() > kMaxDialogs)
    {
        const auto oldest = std::find_if(state_.dialogs.begin(), state_.dialogs.end(), only_back);
        if (oldest == state_.dialogs.end())
            break;
        state_.dialogs.erase(oldest);
    }
}

void Messages::block(std::string title, std::string body)
{
    block(widgets::problem(std::move(title), std::move(body)));
}

void Messages::unplayable(bool locked, const char *limit)
{
    // Bedtime or used-up time: no PIN answers it here, so Back only.
    if (limit)
    {
        block(tr("Viewing is unavailable"), tr(limit));
        return;
    }
    if (!locked)
    {
        block(tr("Channel unavailable"), tr("It may have left the list. Choose another channel."));
        return;
    }
    widgets::DialogView view = widgets::problem(tr("Channel locked"), tr("This needs the parent PIN."));
    view.verbs = {{tr("Unlock"), widgets::Verb::unlock}, {tr("Back"), widgets::Verb::back}};
    block(std::move(view));
}

void Messages::drop_unlock()
{
    std::erase_if(state_.dialogs,
                  [](const widgets::DialogView &view)
                  {
                      return std::any_of(view.verbs.begin(), view.verbs.end(),
                                         [](const widgets::DialogVerb &verb)
                                         { return verb.verb == widgets::Verb::unlock; });
                  });
}

void Messages::expire(std::int64_t now_unix, std::int64_t source)
{
    std::erase_if(state_.dialogs, [&](const widgets::DialogView &view)
                  { return view.ends_unix != 0 && now_unix >= view.ends_unix; });
    // Another source in use: Watch would play the wrong list, so it goes; the reminder stays.
    for (auto &view : state_.dialogs)
        if (!view.channel.empty() && view.source != source)
        {
            std::erase_if(view.verbs, [](const widgets::DialogVerb &verb)
                          { return verb.verb == widgets::Verb::watch; });
            view.channel.clear();
            view.focus = static_cast<unsigned>(view.verbs.size() - 1);
            view.serial = ++state_.dialog_serial; // shown again as it now is
        }
}

std::optional<widgets::DialogView> Messages::blocking() const
{
    if (state_.dialogs.empty())
        return std::nullopt;
    return state_.dialogs.front();
}

void Messages::answered()
{
    if (!state_.dialogs.empty())
        state_.dialogs.pop_front();
}

std::optional<widgets::FieldMessage> Messages::field(FieldId id) const
{
    if (id == FieldId::none || state_.field != id)
        return std::nullopt;
    return state_.field_message;
}

void Messages::set_field(FieldId id, std::optional<widgets::FieldMessage> message)
{
    if (message)
    {
        state_.field = id;
        state_.field_message = std::move(*message);
    }
    else if (state_.field == id)
    {
        state_.field = FieldId::none;
        state_.field_message = {};
    }
}

void Messages::storage_done(const StorageOutcome &outcome)
{
    switch (outcome.result)
    {
    case StorageResult::none:
        break;
    case StorageResult::backed_up:
        confirm(ToastCode::backup_saved);
        break;
    case StorageResult::restored:
        confirm(ToastCode::backup_restored);
        break;
    case StorageResult::imported:
        confirm(ToastCode::imported);
        break;
    case StorageResult::report_saved:
        confirm(ToastCode::report_saved);
        break;
    case StorageResult::failed:
        block(tr("Couldn't use the USB drive"), tr(outcome.error.c_str()));
        break;
    }
}

std::vector<std::string> Messages::sources_notes(std::int64_t source) const
{
    std::vector<std::string> notes;
    for (const auto &note : state_.notes)
        if (note.source == source)
            notes.push_back(note.text);
    return notes;
}

void Messages::offer_update(std::string version)
{
    if (version != state_.update_version)
        state_.update_seen = false;
    state_.update_version = std::move(version);
}

} // namespace ptv

namespace ptv
{
namespace
{
std::string getting(ListKind kind)
{
    switch (kind)
    {
    case ListKind::movies:
        return tr("Getting movies");
    case ListKind::series:
        return tr("Getting series");
    case ListKind::episodes:
        return tr("Getting episodes");
    case ListKind::channels:
        break;
    }
    return tr("Getting channels");
}
std::string not_got(ListKind kind, const std::string &source)
{
    switch (kind)
    {
    case ListKind::movies:
        return locale::fill(tr("Couldn't get %s's movies"), {source});
    case ListKind::series:
        return locale::fill(tr("Couldn't get %s's series"), {source});
    case ListKind::episodes:
        return tr("Couldn't get the episodes");
    case ListKind::channels:
        break;
    }
    return locale::fill(tr("Couldn't get %s's channels"), {source});
}
std::string has_none(ListKind kind, const std::string &source)
{
    switch (kind)
    {
    case ListKind::movies:
        return locale::fill(tr("%s has no movies"), {source});
    case ListKind::series:
        return locale::fill(tr("%s has no series"), {source});
    case ListKind::episodes:
        return tr("This series has no episodes");
    case ListKind::channels:
        break;
    }
    return locale::fill(tr("%s has no channels"), {source});
}
widgets::EmptyView empty(widgets::EmptyKind kind, std::string title, std::string hint = {},
                         widgets::EmptyAction action = widgets::EmptyAction::none,
                         std::string button = {})
{
    return {kind, std::move(title), std::move(hint), action, std::move(button)};
}
} // namespace

InlineState Messages::inline_for(const ListState &list) const
{
    using widgets::EmptyAction;
    using widgets::EmptyKind;
    using Show = InlineState::Show;
    InlineState state;
    const auto show_empty = [&](widgets::EmptyView view)
    {
        state.show = Show::empty;
        state.empty = std::move(view);
        return state;
    };
    if (!list.any_source)
        return show_empty(empty(EmptyKind::no_source, tr("Add a source to start watching"), {},
                                EmptyAction::add_source, tr("Add source")));
    if (list.all_off)
        return show_empty(empty(EmptyKind::all_off, tr("All your sources are off"), {},
                                EmptyAction::go_to_sources, tr("Go to Sources")));
    if (list.items)
        return state;
    if (list.loading_since)
    {
        switch (widgets::LoadTimer::stage(list.loading_since, state_.now_ms))
        {
        case widgets::LoadStage::none:
            state.show = Show::nothing;
            break;
        case widgets::LoadStage::waiting:
            state.show = Show::skeleton;
            break;
        case widgets::LoadStage::long_wait:
            state.show = Show::progress;
            state.progress.label = getting(list.kind);
            if (list.so_far > 0)
                state.progress.detail =
                    locale::fill(tr("%s so far"), {locale::number(list.so_far)});
            if (list.downloading)
                state.progress.cancel = tr("Cancel");
            state.progress.focused = list.cancel_focused;
            break;
        }
        return state;
    }
    if (!list.has_list && list.cancelled)
        return show_empty(empty(EmptyKind::no_list, tr("Not refreshed yet"), {},
                                EmptyAction::try_again, tr("Refresh")));
    if (!list.has_list)
        return show_empty(empty(EmptyKind::no_list, not_got(list.kind, list.source), {},
                                EmptyAction::try_again, tr("Try again")));
    if (list.source_has_none)
        return show_empty(empty(EmptyKind::no_list, has_none(list.kind, list.source)));
    if (!list.query.empty())
        return show_empty(empty(EmptyKind::no_results,
                                locale::fill(tr("No results for \xe2\x80\x9c%s\xe2\x80\x9d"),
                                             {list.query}),
                                tr("Check the spelling")));
    if (list.filtered)
        return show_empty(empty(EmptyKind::filtered, tr("Nothing here with these filters"), {},
                                EmptyAction::clear_filters, tr("Clear filters")));
    if (list.favorites)
        return show_empty(empty(EmptyKind::filtered, tr("No favorites yet"),
                                tr("Press Square on a channel to add it")));
    if (list.watched)
        return show_empty(empty(EmptyKind::filtered, tr("Nothing watched yet"),
                                tr("Channels you watch show here")));
    // Nothing set that Clear filters would undo: parental rules, or an empty category.
    if (list.kids_only)
        return show_empty(empty(EmptyKind::filtered, tr("Kids-only mode is on"),
                                tr("No category is approved for kids yet. A parent can approve "
                                   "categories or leave kids-only mode in Settings.")));
    if (list.hidden)
        return show_empty(empty(EmptyKind::filtered, tr("Hidden by parental controls")));
    if (list.viewer_hidden)
        return show_empty(empty(EmptyKind::filtered, tr("Some categories are hidden")));
    return show_empty(empty(EmptyKind::filtered, tr("Nothing in this list")));
}

widgets::InlineMessage Messages::partial(ListKind kind, const std::string &source)
{
    switch (kind)
    {
    case ListKind::movies:
        return {locale::fill(tr("%s's movies aren't in yet"), {source})};
    case ListKind::series:
        return {locale::fill(tr("%s's series aren't in yet"), {source})};
    case ListKind::episodes:
        return {locale::fill(tr("%s's episodes aren't in yet"), {source})};
    case ListKind::channels:
        break;
    }
    return {locale::fill(tr("%s's channels aren't in yet"), {source})};
}

} // namespace ptv
