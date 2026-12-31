// ProsperoTV - The words for status and notice codes, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/status_text.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/model.hpp"
#include "tv/persisted_text.hpp"
#include "tv/vod.hpp"
#include <optional>
#include <string_view>

namespace ptv
{
namespace
{
// What a wording's first value is. The others are as they are; a line's inner lines come last.
enum class Arg : std::uint8_t
{
    text,   // as it is
    number, // digits, grouped
    count,  // digits: english is the one form, other the other
};
template <class Code> struct Key
{
    Code code;
    const char *english;
    Arg arg = Arg::text;
    const char *other = nullptr;
};

const Key<VodStatus> kVod[] = {
    {VodStatus::choose_kind, "Choose Movies or Series."},
    {VodStatus::choose_source,
     "Choose a playlist or Xtream account in Sources to browse on-demand titles."},
    {VodStatus::playlist_empty, "The playlist has no titles in this list."},
    {VodStatus::playlist_titles, "On-demand titles from the playlist"},
    {VodStatus::provider_empty, "The provider has no titles in this list."},
    {VodStatus::saved_list, "Saved on-demand list"},
    {VodStatus::not_started, "The on-demand download could not start."},
    {VodStatus::showing_saved, "Showing the saved titles."},
    {VodStatus::up_to_date, "On-demand list up to date"},
    {VodStatus::not_saved, "List loaded, but it could not be saved."},
    {VodStatus::first_titles, "The first %u titles of a longer list", Arg::number},
    {VodStatus::saving_films, "Saving %s film…", Arg::count, "Saving %s films…"},
    {VodStatus::saving_shows, "Saving %s series…", Arg::count, "Saving %s series…"},
    {VodStatus::saving_list, "Saving the list…"},
    {VodStatus::wait_stopping, "Waiting for the previous download to stop"},
    {VodStatus::wait_saving, "Waiting for the list to be saved"},
    {VodStatus::wait_channels, "Waiting for the channel list"},
    {VodStatus::wait_guide, "Waiting for the program guide"},
    {VodStatus::wait_other, "Waiting for another list"},
    {VodStatus::reading_films, "Reading the saved films…"},
    {VodStatus::reading_list, "Loading the saved list…"},
    {VodStatus::reading_shows, "Reading the saved series…"},
    {VodStatus::loading_details, "Loading title details…"},
    {VodStatus::downloading_episodes, "Downloading the episodes…"},
    {VodStatus::downloading_films, "Downloading films…"},
    {VodStatus::downloading_shows, "Downloading series…"},
    {VodStatus::downloading_films_count, "Downloading films: %s so far", Arg::number},
    {VodStatus::downloading_shows_count, "Downloading series: %s so far", Arg::number},
    {VodStatus::no_account, "Set up an Xtream account in Sources."},
    {VodStatus::list_failed, "The provider's on-demand list could not be downloaded."},
    {VodStatus::no_connection, "The on-demand connection could not start."},
    {VodStatus::details_failed, "Title details could not be downloaded."},
    {VodStatus::details_full, "The provider metadata cache is full."},
};

const Key<ModelStatus> kModel[] = {
    {ModelStatus::guide_not_started, "The guide download could not start."},
    {ModelStatus::guide_no_matches, "No programs matched this source's channels."},
    {ModelStatus::guide_truncated, "Guide loaded; this provider exceeded the program limit."},
    {ModelStatus::guide_up_to_date, "Guide up to date"},
    {ModelStatus::guide_saved, "Showing the saved programs."},
    {ModelStatus::guide_not_saved, "Guide loaded, but could not be saved."},
    {ModelStatus::guide_failed_saved, "Guide update failed. Showing the saved programs."},
    {ModelStatus::guide_failed, "The program guide could not be downloaded."},
    {ModelStatus::guide_unreadable, "Couldn't read the saved programs."},
    {ModelStatus::guide_none, "This source has not supplied a program guide."},
    {ModelStatus::guide_downloading, "Downloading the program guide"},
    {ModelStatus::check_idle, "Checks visible live channels only"},
    {ModelStatus::checking, "Checking source"},
    {ModelStatus::check_stopped, "Check stopped"},
    {ModelStatus::check_not_saved, "Check results could not be saved"},
    {ModelStatus::check_stopped_playback, "Check stopped for playback or preview"},
    {ModelStatus::check_stopped_refresh, "Check stopped for source refresh"},
    {ModelStatus::check_stopped_source, "Check stopped for source change"},
    {ModelStatus::check_stopped_recording, "Check stopped for recording"},
    {ModelStatus::check_refused, "Check stopped: provider refused a request"},
    {ModelStatus::check_no_worker, "Check worker could not start"},
    {ModelStatus::check_finished, "Check finished"},
    {ModelStatus::check_passed, "Passed: %s", Arg::number},
    {ModelStatus::check_failed, "Failed: %s", Arg::number},
    {ModelStatus::check_skipped, "Skipped: %s", Arg::number},
    {ModelStatus::check_total, "Total: %s", Arg::number},
    {ModelStatus::search_waiting_channels, "Waiting for the channel list"},
    {ModelStatus::search_unavailable, "Unavailable for this source"},
    {ModelStatus::search_discovering, "Searching %s more saved list…", Arg::count,
     "Searching %s more saved lists…"},
    {ModelStatus::search_missing, "%s saved list unavailable; refresh in Sources.", Arg::count,
     "%s saved lists unavailable; refresh in Sources."},
    {ModelStatus::search_offline, "Searched your saved lists"},
    {ModelStatus::search_movies, "Movies: %s"},
    {ModelStatus::search_shows, "Series: %s"},
    {ModelStatus::search_guide, "Guide: %s"},
    {ModelStatus::search_guide_loading, "Loading"},
    {ModelStatus::search_guide_saved, "Saved programs"},
    {ModelStatus::search_guide_missing, "No guide available"},
    {ModelStatus::search_prompt, "Enter a title or channel name to search everything."},
    {ModelStatus::search_wait_channels, "No matches yet. The channel list is still loading."},
    {ModelStatus::search_wait_both, "No matches yet. Movies and series are still loading."},
    {ModelStatus::search_wait_films, "No matches yet. Movies are still loading."},
    {ModelStatus::search_wait_shows, "No matches yet. Series are still loading."},
    {ModelStatus::search_wait_sources,
     "No matches yet. The other saved sources are still being searched."},
    {ModelStatus::search_wait_guide, "No matches yet. The program guide is still loading."},
    {ModelStatus::search_no_matches, "No matches in the available lists."},
    {ModelStatus::starting, "Starting"},
    {ModelStatus::no_source, "No source"},
    {ModelStatus::saved_copy, "Saved copy"},
    {ModelStatus::loading, "Loading"},
    {ModelStatus::updating, "Updating"},
    {ModelStatus::update_failed, "Update failed"},
    {ModelStatus::up_to_date, "Up to date"},
    {ModelStatus::not_saved, "Not saved"},
    {ModelStatus::no_channels, "No channels"},
    {ModelStatus::source_playlist, "your playlist"},
    {ModelStatus::source_xtream, "your Xtream account"},
    {ModelStatus::source_portal, "your MAC-code portal"},
    {ModelStatus::source_hdhomerun, "your HDHomeRun tuner"},
    {ModelStatus::source_tvheadend, "your Tvheadend server"},
    {ModelStatus::source_none, "no source"},
    {ModelStatus::no_channels_yet, "No channels yet"},
    {ModelStatus::not_refreshed, "Not refreshed yet"},
    {ModelStatus::add_source, "Add a playlist or account on the Sources tab."},
    {ModelStatus::showing_saved_copy, "Showing the copy saved on this console"},
    {ModelStatus::copy_fresh, "It is up to date. Press Options to download it again."},
    {ModelStatus::copy_stale, "A newer copy is being downloaded in the background."},
    {ModelStatus::downloading_list, "Downloading the channel list"},
    {ModelStatus::first_download, "Nothing is saved on this console yet. This happens once."},
    {ModelStatus::update_not_started_yet, "The update has not started yet"},
    {ModelStatus::wait_saving, "Waiting for the list to be saved"},
    {ModelStatus::wait_stopping, "Waiting for the previous download to stop"},
    {ModelStatus::saved_while_downloading, "Showing the saved copy while a new one downloads."},
    {ModelStatus::nothing_saved_downloading, "Nothing is saved yet. Downloading it now."},
    {ModelStatus::saved_meanwhile, "The saved channels stay available meanwhile."},
    {ModelStatus::first_time, "This can take a minute the first time."},
    {ModelStatus::update_not_started, "The update could not start"},
    {ModelStatus::try_again, "Press Options to try again."},
    {ModelStatus::update_not_started_retry, "The update could not start. Try again."},
    {ModelStatus::downloaded_not_saved, "Downloaded, but not saved"},
    {ModelStatus::update_failed_title, "The update failed"},
    {ModelStatus::list_not_downloaded, "The channel list could not be downloaded"},
    {ModelStatus::showing_saved_list, "Showing the saved channel list."},
    {ModelStatus::downloading_first, "Downloading the first copy."},
    {ModelStatus::problem_network, "The console could not start its network connection."},
    {ModelStatus::problem_no_playable,
     "The playlist has no channels that can be played (%u entries skipped).", Arg::number},
    {ModelStatus::problem_http, "The server answered with error %d."},
    {ModelStatus::problem_timeout, "The server took too long to answer."},
    {ModelStatus::problem_too_large, "The channel list is larger than this app can load."},
    {ModelStatus::problem_address, "The address is not one this app can open."},
    {ModelStatus::problem_redirect, "The server sent the app in a circle."},
    {ModelStatus::problem_stopped, "The download was stopped."},
    {ModelStatus::problem_unreachable, "The server could not be reached (code %d)."},
    {ModelStatus::problem_refused, "The server turned the download away."},
    {ModelStatus::problem_no_answer, "The server didn't answer."},
    {ModelStatus::failure_channel, "this channel"},
    {ModelStatus::failure_offline, "The channel may be offline right now."},
    {ModelStatus::already_saved, "This account is already saved as %s."},
    {ModelStatus::verbatim, nullptr}, // the first value, as it is
    {ModelStatus::saved_source, nullptr},
    {ModelStatus::using_source, "Using %s"},
    {ModelStatus::now_using_source, "Now using %s"},
    {ModelStatus::downloading_source, "Downloading %s"},
    {ModelStatus::detail_saved, "%1$s channel from %2$s.", Arg::count, "%1$s channels from %2$s."},
    {ModelStatus::detail_not_saved,
     "%s channel. The console's storage refused the copy, so it lasts until ProsperoTV is closed.",
     Arg::count,
     "%s channels. The console's storage refused the copy, so it lasts until ProsperoTV is "
     "closed."},
    // After the problem, its inner line: two sentences.
    {ModelStatus::update_failed_detail, "Showing the %s channel saved on this console.", Arg::count,
     "Showing the %s channels saved on this console."},
    {ModelStatus::channel_count, "%s channel", Arg::count, "%s channels"},
    {ModelStatus::showing_first, "Showing the first channel.", Arg::count,
     "Showing the first %s channels."},
    {ModelStatus::expiry_detail, "%s. Check the account details in Sources."},
};

// Where a notice's body comes from.
enum class Body : std::uint8_t
{
    key,  // its own key, or nothing
    arg,  // the first value, as it is
    job,  // the first value, a failed job's result
    file, // the first value, a path: its file
    line, // the first line, worded, if there is one
};
struct NoticeKey
{
    NoticeCode code;
    const char *title;
    const char *body;
    Body from = Body::key;
};

const NoticeKey kNotice[] = {
    {NoticeCode::check_unavailable, "Source check is unavailable",
     "Stop playback, previews and recording first."},
    {NoticeCode::check_not_saved, "Check results could not be saved", nullptr},
    {NoticeCode::programme_not_started, "This program has not started", nullptr},
    {NoticeCode::no_catch_up, "Catch-up is not available for this program", nullptr},
    {NoticeCode::guide_url_not_saved, "The guide address could not be saved",
     "Use an HTTP or HTTPS XMLTV address, or leave it empty."},
    {NoticeCode::guide_match_not_saved, "The guide match could not be saved", nullptr},
    {NoticeCode::home_loading_episodes, "Loading episodes before playback",
     "Press Circle to cancel."},
    {NoticeCode::home_channel_unavailable, "Channel unavailable",
     "It may have left the list. Choose another channel."},
    {NoticeCode::home_episode_unavailable, "Next episode unavailable",
     "Starting your saved episode. Resume from Home again to retry the episode list."},
    {NoticeCode::schedule_locked, "Unlock parental controls before scheduling programs", nullptr},
    {NoticeCode::no_usb_drive, "Connect a writable USB drive",
     "Recording uses /mnt/usb0 through /mnt/usb7"},
    {NoticeCode::schedule_not_saved, "Schedule could not be saved",
     "Recordings cannot overlap. Keep at most 128 program jobs."},
    {NoticeCode::recording_scheduled, "Recording scheduled",
     "Keep ProsperoTV running; the console cannot wake for a program."},
    {NoticeCode::reminder_set, "Reminder set",
     "Keep ProsperoTV running; the console cannot wake for a program."},
    {NoticeCode::recording_stopping, "Stopping recording", nullptr},
    {NoticeCode::programme_job_removed, "Program job removed", nullptr},
    {NoticeCode::recording_saved, "Recording saved", nullptr, Body::file},
    {NoticeCode::recording_failed, "Recording failed", nullptr, Body::job},
    {NoticeCode::programme_starting, "Program starting", nullptr, Body::arg},
    {NoticeCode::recording_conflict, "Recording conflict", nullptr, Body::arg},
    {NoticeCode::recording_drive_missing, "Recording failed", "Connect the selected USB drive"},
    {NoticeCode::recording_started, "Recording started", nullptr, Body::arg},
    {NoticeCode::recording_not_started, "Recording failed", nullptr, Body::arg},
    {NoticeCode::schedules_not_opened, "Program schedules could not be opened", nullptr},
    {NoticeCode::parental_unreadable, "Parental settings could not be read",
     "Playback is locked until the profile settings are recovered."},
    {NoticeCode::keyboard_unavailable, "The keyboard is not available",
     "Close ProsperoTV and open it again."},
    {NoticeCode::last_channel_not_saved, "The last channel could not be saved", nullptr},
    {NoticeCode::update_running_source, "An update is running",
     "Wait for it to finish, then choose the source again."},
    {NoticeCode::choice_not_saved, "The choice could not be saved",
     "It holds until ProsperoTV is closed."},
    {NoticeCode::now_using, nullptr, nullptr}, // the title is the line
    {NoticeCode::update_running_edit, "An update is running",
     "Wait for it to finish, then edit the source."},
    {NoticeCode::server_unusable, "That server address cannot be used",
     "It must start with http:// or https://."},
    {NoticeCode::update_not_started, "The update could not start", "Press Options to try again."},
    {NoticeCode::list_updated, "Lists refreshed", nullptr, Body::line},
    {NoticeCode::too_many_channels, "This source has more channels than ProsperoTV holds", nullptr,
     Body::line},
    {NoticeCode::list_not_updated, "Couldn't refresh the channel list", nullptr, Body::line},
    {NoticeCode::library_unreadable, "Library settings could not be opened", nullptr},
    {NoticeCode::import_failed, "A source could not be imported", nullptr},
    {NoticeCode::addresses_not_saved, "The addresses could not be saved", nullptr},
    {NoticeCode::address_listed, "This address is already in the list", nullptr},
    {NoticeCode::addresses_full, "A source keeps up to 16 addresses", nullptr},
    {NoticeCode::keep_one_address, "Keep at least one address turned on",
     "Turn on or add another address first."},
    {NoticeCode::finish_form, "Finish the open form first", nullptr},
    {NoticeCode::long_http_settings, "Edit long HTTP settings from the paired phone", nullptr},
    {NoticeCode::expiry_passed, "Account expiry date has passed", nullptr, Body::line},
    {NoticeCode::expiry_soon, "Account expires within a week", nullptr, Body::line},
    {NoticeCode::update_running_choose, "An update is running",
     "Wait for it to finish, then choose a source."},
    {NoticeCode::source_choice_not_saved, "The source choice could not be saved", nullptr},
    {NoticeCode::tv_server_not_saved, "The TV server details could not be saved",
     "Check the address and account details."},
    {NoticeCode::source_not_saved, "The source could not be saved", nullptr, Body::line},
    {NoticeCode::continue_not_saved, "Continue watching could not be saved", nullptr},
    {NoticeCode::position_not_saved, "Playback position could not be saved", nullptr},
    {NoticeCode::sleep_finished, "Sleep timer finished", "Choose a channel to watch again."},
    {NoticeCode::usb_playlist_gone, "The USB playlist is no longer available", nullptr},
    {NoticeCode::parental_not_saved, "Parental settings could not be saved", nullptr},
    {NoticeCode::pin_required, "Parent PIN required", "This needs the parent PIN."},
    {NoticeCode::parental_restore, "Parental settings could not be read",
     "Restore the profile's parental settings from a trusted backup outside the app."},
    {NoticeCode::pin_attempts, "Too many PIN attempts", "Wait 30 seconds before trying again."},
    {NoticeCode::parental_locked, "Parental controls locked", nullptr},
    {NoticeCode::kids_needs_pin, "Parental settings could not be saved",
     "Set a PIN before enabling kids mode."},
    {NoticeCode::pin_length, "Use a PIN of 4 to 8 digits", nullptr},
    {NoticeCode::pin_unlocked, "Parental controls unlocked for this session", nullptr},
    {NoticeCode::pin_saved, "Parent PIN saved; controls locked", nullptr},
    {NoticeCode::pin_refused, "PIN not accepted",
     "Check the PIN and available storage. Five failed attempts require a 30-second wait."},
    {NoticeCode::picture_closing, "The previous picture is still closing",
     "Choose the channel again in a moment."},
    {NoticeCode::saving_channel_list, "Saving the channel list…", nullptr},
    {NoticeCode::categories_locked, "Category settings could not be read",
     "Locked categories stay locked until they can be read."},
    {NoticeCode::pin_mismatch, "The PINs don't match", nullptr},
    {NoticeCode::field_needs_scheme, "Start with http:// or https://", nullptr},
    {NoticeCode::field_bad_address, "Check the address for typos", nullptr},
    {NoticeCode::field_needs_user, "Enter a user name", nullptr},
    {NoticeCode::field_needs_password, "Enter a password", nullptr},
    {NoticeCode::field_check_account, "Check the user name and password", nullptr},
    {NoticeCode::field_bad_mac, "Use six pairs, like 00:1A:79:12:34:56", nullptr},
    {NoticeCode::field_bad_header, "Write it as Name: value", nullptr},
    {NoticeCode::field_already_saved, "Already saved as another source", nullptr},
    {NoticeCode::field_check_details, "Check the address and account details", nullptr},
    {NoticeCode::field_wait_update, "Wait for the update to finish", nullptr},
    {NoticeCode::field_not_saved, "Saving failed", nullptr},
    {NoticeCode::field_listed, "Already in the list", nullptr},
    {NoticeCode::field_full, "Remove an address first", nullptr},
};

template <class Code, std::size_t N> const Key<Code> *find(const Key<Code> (&table)[N], Code code)
{
    for (const auto &key : table)
        if (key.code == code)
            return &key;
    return nullptr;
}
const NoticeKey *find(NoticeCode code)
{
    for (const auto &key : kNotice)
        if (key.code == code)
            return &key;
    return nullptr;
}

// A value of digits as a number; nothing for anything else.
std::optional<std::uint64_t> digits(const std::string &value)
{
    std::uint64_t n = 0;
    if (value.empty() || value.size() > 19)
        return std::nullopt;
    for (const char c : value)
        if (c < '0' || c > '9')
            return std::nullopt;
        else
            n = n * 10 + static_cast<unsigned>(c - '0');
    return n;
}
// A number grouped, or a value that is not one as it is.
std::string number(const std::string &value)
{
    const auto n = digits(value);
    return n ? locale::number(*n) : value;
}
template <class Code> std::string said(const Key<Code> *key, const std::vector<std::string> &args)
{
    if (!key)
        return {};
    if (!key->english)
        return args.empty() ? std::string{} : args.front();
    if (key->arg == Arg::count && !args.empty())
        // The other form when the value is not a number.
        if (const auto n = digits(args.front()))
            return locale::count(key->english, key->other, *n, {args.begin() + 1, args.end()});
    auto values = args;
    if (key->arg != Arg::text && !values.empty())
        values.front() = number(values.front());
    return locale::fill(key->arg == Arg::count ? tr_plural(key->english, key->other, 100).c_str()
                                               : tr(key->english),
                        values);
}
} // namespace

std::string status_text(VodStatus code, const std::vector<std::string> &args)
{
    return said(find(kVod, code), args);
}
std::string status_text(ModelStatus code, const std::vector<std::string> &args)
{
    return status_text(say(code, args));
}
std::string status_text(const StatusLine<ModelStatus> &line)
{
    if (line.code == ModelStatus::saved_source && line.args.size() == 3)
        return source_display_name(static_cast<std::int64_t>(digits(line.args[1]).value_or(0)),
                                   static_cast<int>(digits(line.args[2]).value_or(0)),
                                   line.args[0]);
    const bool after_problem = line.code == ModelStatus::update_failed_detail;
    auto values = line.args;
    if (!after_problem)
        for (const auto &inner : line.inner)
            values.push_back(status_text(inner));
    auto text = said(find(kModel, line.code), values);
    if (after_problem && !line.inner.empty())
        text = status_text(line.inner.front()) + " " + text;
    for (const ModelStatus then : line.then)
        text += " " + status_text(then);
    return text;
}
NoticeText notice_text(const Notice &notice)
{
    if (notice.code == NoticeCode::text)
        return {notice.title, notice.body};
    const auto *key = find(notice.code);
    if (!key)
        return {};
    const std::string arg = notice.args.empty() ? std::string{} : notice.args.front();
    const std::string line =
        notice.lines.empty() ? std::string{} : status_text(notice.lines.front());
    return {key->title ? std::string(tr(key->title)) : line,
            key->from == Body::arg    ? arg
            : key->from == Body::file ? file_name_text(arg)
            : key->from == Body::job  ? job_result_text(3, arg)
            : key->from == Body::line ? line
            : key->body               ? std::string(tr(key->body))
                                      : std::string{}};
}

const char *status_key(VodStatus code)
{
    const auto *key = find(kVod, code);
    return key ? key->english : nullptr;
}
const char *status_key(ModelStatus code)
{
    const auto *key = find(kModel, code);
    return key ? key->english : nullptr;
}
bool status_worded(ModelStatus code)
{
    return find(kModel, code) != nullptr;
}
bool notice_worded(NoticeCode code)
{
    return find(code) != nullptr;
}
std::vector<const char *> status_keys()
{
    std::vector<const char *> keys;
    for (const auto &key : kVod)
        if (key.arg != Arg::count)
            keys.push_back(key.english);
    for (const auto &key : kModel)
        if (key.arg != Arg::count && key.english)
            keys.push_back(key.english);
    for (const auto &key : kNotice)
        for (const char *english : {key.title, key.body})
            if (english)
                keys.push_back(english);
    return keys;
}
std::vector<std::pair<const char *, const char *>> status_plurals()
{
    std::vector<std::pair<const char *, const char *>> plurals;
    for (const auto &key : kVod)
        if (key.arg == Arg::count)
            plurals.emplace_back(key.english, key.other);
    for (const auto &key : kModel)
        if (key.arg == Arg::count)
            plurals.emplace_back(key.english, key.other);
    return plurals;
}

// ---- the model's lines, worded ----

std::string VodLibrary::status() const
{
    return status_text(status_line());
}
std::string Model::search_status() const
{
    const auto state = [this](const VodLibrary &library)
    {
        return refresh_running() && !searching_ ? status_text(ModelStatus::search_waiting_channels)
               : library.available()            ? library.status()
                                                : status_text(ModelStatus::search_unavailable);
    };
    // Lists still to answer, then the sources whose list is not saved, else all were read.
    const std::size_t pending = discovery_rest_.size() + (discovering() ? 1u : 0u);
    const auto saved = pending ? status_text(ModelStatus::search_discovering,
                                             {std::to_string(pending)})
                       : discovery_missing_ ? status_text(ModelStatus::search_missing,
                                                          {std::to_string(discovery_missing_)})
                                            : status_text(ModelStatus::search_offline);
    const auto guide_state = status_text(guide_refreshing() ? ModelStatus::search_guide_loading
                                         : guide().count()  ? ModelStatus::search_guide_saved
                                                            : ModelStatus::search_guide_missing);
    return saved + " · " + status_text(ModelStatus::search_movies, {state(search_movies_)}) +
           " · " + status_text(ModelStatus::search_shows, {state(search_shows_)}) + " · " +
           status_text(ModelStatus::search_guide, {guide_state});
}
std::string Model::search_empty_text() const
{
    return status_text(search_empty());
}
std::string Model::source_check_status() const
{
    const auto result = [](ModelStatus code, std::size_t n)
    { return " · " + status_text(code, {std::to_string(n)}); };
    return status_text(check_message_) + result(ModelStatus::check_passed, check_passed_) +
           result(ModelStatus::check_failed, check_failed_) +
           result(ModelStatus::check_skipped, check_skipped_) +
           result(ModelStatus::check_total, check_total_);
}
std::string Model::guide_status() const
{
    return status_text(guide_status_);
}
std::string Model::programme_notice() const
{
    if (!programme_notice_)
        return {};
    const auto text = notice_text(*programme_notice_);
    return text.body.empty() ? text.title : text.title + ": " + text.body;
}
std::string Model::status() const
{
    return status_text(status_);
}
std::string Model::source_title() const
{
    return status_text(source_title_);
}
std::string Model::source_detail() const
{
    return status_text(source_detail_);
}
std::string Model::catalog_error() const
{
    return status_text(catalog_error_);
}
// Worded as they are taken, for readers of title and body; App words them by code.
std::vector<Notice> Model::take_notices()
{
    auto notices = std::exchange(notices_, {});
    for (auto &notice : notices)
        if (notice.code != NoticeCode::text)
        {
            auto text = notice_text(notice);
            notice.title = std::move(text.title);
            notice.body = std::move(text.body);
        }
    return notices;
}
const PlaybackFailure *Model::failure() const
{
    if (!has_failure_)
        return nullptr;
    failure_shown_ = failure_;
    if (failure_shown_.channel_name.empty())
        failure_shown_.channel_name = status_text(ModelStatus::failure_channel);
    if (failure_shown_.reason.empty())
        failure_shown_.reason = status_text(ModelStatus::failure_offline);
    return &failure_shown_;
}
std::string Model::take_programme_notice()
{
    auto notice = programme_notice();
    programme_notice_.reset();
    return notice;
}
} // namespace ptv
