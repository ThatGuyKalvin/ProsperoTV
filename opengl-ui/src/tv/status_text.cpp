// ProsperoTV - The words for status and notice codes, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/status_text.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/model.hpp"
#include "tv/vod.hpp"
#include <optional>

namespace ptv
{
namespace
{
// What a wording's first value is.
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
    {VodStatus::choose_kind, "Choose Movies or TV shows."},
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
    {VodStatus::saving_shows, "Saving %s TV show…", Arg::count, "Saving %s TV shows…"},
    {VodStatus::saving_list, "Saving the list…"},
    {VodStatus::wait_stopping, "Waiting for the previous download to stop"},
    {VodStatus::wait_saving, "Waiting for the list to be saved"},
    {VodStatus::wait_channels, "Waiting for the channel list"},
    {VodStatus::wait_guide, "Waiting for the programme guide"},
    {VodStatus::wait_other, "Waiting for another list"},
    {VodStatus::reading_films, "Reading the saved films…"},
    {VodStatus::reading_list, "Loading the saved list…"},
    {VodStatus::reading_shows, "Reading the saved TV shows…"},
    {VodStatus::loading_details, "Loading title details..."},
    {VodStatus::downloading_episodes, "Downloading the episodes…"},
    {VodStatus::downloading_films, "Downloading films…"},
    {VodStatus::downloading_shows, "Downloading TV shows…"},
    {VodStatus::downloading_films_count, "Downloading films: %s so far", Arg::number},
    {VodStatus::downloading_shows_count, "Downloading TV shows: %s so far", Arg::number},
    // no_account and no_connection now go through tr() but are not translated yet; L3 adds them.
    {VodStatus::no_account, "Set up an Xtream account in Sources."},
    {VodStatus::list_failed, "The provider's on-demand list could not be downloaded."},
    {VodStatus::no_connection, "The on-demand connection could not start."},
    {VodStatus::details_failed, "Title details could not be downloaded."},
    {VodStatus::details_full, "The provider metadata cache is full."},
};

const Key<ModelStatus> kModel[] = {
    {ModelStatus::guide_not_started, "The guide download could not start."},
    {ModelStatus::guide_no_matches, "No programmes matched this source's channels."},
    {ModelStatus::guide_truncated, "Guide loaded; this provider exceeded the programme limit."},
    {ModelStatus::guide_up_to_date, "Guide up to date"},
    {ModelStatus::guide_saved, "Showing the saved programmes."},
    {ModelStatus::guide_not_saved, "Guide loaded, but could not be saved."},
    {ModelStatus::guide_failed_saved, "Guide update failed. Showing the saved programmes."},
    {ModelStatus::guide_failed, "The programme guide could not be downloaded."},
    {ModelStatus::guide_unreadable, "Couldn't read the saved programmes."},
    {ModelStatus::guide_none, "This source has not supplied a programme guide."},
    {ModelStatus::guide_downloading, "Downloading the programme guide"},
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
    {ModelStatus::check_passed, "Passed"},
    {ModelStatus::check_failed, "Failed"},
    {ModelStatus::check_skipped, "Skipped"},
    {ModelStatus::check_total, "Total"},
    {ModelStatus::search_waiting_channels, "Waiting for the channel list"},
    {ModelStatus::search_unavailable, "Unavailable for this source"},
    {ModelStatus::search_discovering, "Searching saved sources…"},
    {ModelStatus::search_missing, "saved lists unavailable; refresh in Sources."},
    {ModelStatus::search_offline, "Saved sources searched offline"},
    {ModelStatus::search_movies, "Movies"},
    {ModelStatus::search_shows, "TV shows"},
    {ModelStatus::search_guide, "Guide"},
    {ModelStatus::search_guide_loading, "Loading"},
    {ModelStatus::search_guide_saved, "Saved programmes"},
    {ModelStatus::search_guide_missing, "No guide available"},
    {ModelStatus::search_prompt, "Enter a title or channel name to search everything."},
    {ModelStatus::search_wait_channels, "No matches yet. The channel list is still loading."},
    {ModelStatus::search_wait_both, "No matches yet. Films and TV shows are still loading."},
    {ModelStatus::search_wait_films, "No matches yet. Films are still loading."},
    {ModelStatus::search_wait_shows, "No matches yet. TV shows are still loading."},
    {ModelStatus::search_wait_sources,
     "No matches yet. The other saved sources are still being searched."},
    {ModelStatus::search_wait_guide, "No matches yet. The programme guide is still loading."},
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
    {ModelStatus::failure_channel, "this channel"},
    {ModelStatus::failure_offline, "The channel may be offline right now."},
    {ModelStatus::already_saved, "This account is already saved as %s."},
};

// Wordings put together from keys, values and inner lines, as the code once added them.
struct Piece
{
    enum Kind : std::uint8_t
    {
        end,
        key,    // translated
        plain,  // as it is
        arg,    // a value
        number, // a value's digits, grouped
        count,  // a value's digits, counted: text is the one form, other the other
        inner,  // an inner line, worded
    } kind = end;
    const char *text = nullptr;
    unsigned index = 0;
    const char *other = nullptr;
};
constexpr Piece K(const char *text)
{
    return {Piece::key, text, 0};
}
constexpr Piece P(const char *text)
{
    return {Piece::plain, text, 0};
}
constexpr Piece A(unsigned index)
{
    return {Piece::arg, nullptr, index};
}
constexpr Piece N(unsigned index)
{
    return {Piece::number, nullptr, index};
}
constexpr Piece C(const char *one, const char *other, unsigned index)
{
    return {Piece::count, one, index, other};
}
constexpr Piece I(unsigned index)
{
    return {Piece::inner, nullptr, index};
}
constexpr Piece kChannels = C("%s channel", "%s channels", 0);
struct Composite
{
    ModelStatus code;
    Piece pieces[5];
};
const Composite kComposite[] = {
    {ModelStatus::verbatim, {A(0)}},
    {ModelStatus::using_source, {K("Using "), I(0)}},
    {ModelStatus::now_using_source, {K("Now using "), I(0)}},
    {ModelStatus::downloading_source, {K("Downloading "), I(0)}},
    {ModelStatus::detail_saved, {kChannels, K(" from "), I(0), P(".")}},
    {ModelStatus::detail_not_saved,
     {kChannels,
      K(". The console's storage refused the copy, so it lasts until ProsperoTV is closed.")}},
    {ModelStatus::update_failed_detail,
     {I(0), P(" "),
      C("Showing the %s channel saved on this console.",
        "Showing the %s channels saved on this console.", 0)}},
    {ModelStatus::channel_count, {kChannels}},
    {ModelStatus::showing_first, {K("Showing its first "), N(0), P(".")}},
    {ModelStatus::expiry_detail, {A(0), P(". "), K("Check the account details in Sources.")}},
};

// Where a notice's body comes from.
enum class Body : std::uint8_t
{
    key,     // its own key, or nothing
    arg,     // the first value, as it is
    arg_key, // the first value, translated
    line,    // the first line, worded, if there is one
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
    {NoticeCode::programme_not_started, "This programme has not started", nullptr},
    {NoticeCode::no_catch_up, "Catch-up is not available for this programme", nullptr},
    {NoticeCode::guide_url_not_saved, "The guide address could not be saved",
     "Use an HTTP or HTTPS XMLTV address, or leave it empty."},
    {NoticeCode::guide_match_not_saved, "The guide match could not be saved", nullptr},
    {NoticeCode::home_loading_episodes, "Loading episodes before playback",
     "Press Circle to cancel."},
    {NoticeCode::home_channel_unavailable, "Channel unavailable or locked", nullptr},
    {NoticeCode::home_episode_unavailable, "Next episode unavailable",
     "Starting your saved episode. Resume from Home again to retry the episode list."},
    {NoticeCode::schedule_locked, "Unlock parental controls before scheduling programmes", nullptr},
    {NoticeCode::no_usb_drive, "Connect a writable USB drive",
     "Recording uses /mnt/usb0 through /mnt/usb7"},
    {NoticeCode::schedule_not_saved, "Schedule could not be saved",
     "Recordings cannot overlap. Keep at most 128 programme jobs."},
    {NoticeCode::recording_scheduled, "Recording scheduled",
     "Keep ProsperoTV running; the console cannot wake for a programme."},
    {NoticeCode::reminder_set, "Reminder set",
     "Keep ProsperoTV running; the console cannot wake for a programme."},
    {NoticeCode::recording_stopping, "Stopping recording", nullptr},
    {NoticeCode::programme_job_removed, "Programme job removed", nullptr},
    {NoticeCode::recording_saved, "Recording saved", nullptr, Body::arg_key},
    {NoticeCode::recording_failed, "Recording failed", nullptr, Body::arg_key},
    {NoticeCode::programme_starting, "Programme starting", nullptr, Body::arg},
    {NoticeCode::recording_conflict, "Recording conflict", nullptr, Body::arg},
    {NoticeCode::recording_drive_missing, "Recording failed", "Connect the selected USB drive"},
    {NoticeCode::recording_started, "Recording started", nullptr, Body::arg},
    {NoticeCode::recording_not_started, "Recording failed", nullptr, Body::arg},
    {NoticeCode::schedules_not_opened, "Programme schedules could not be opened", nullptr},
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
    {NoticeCode::address_not_changed, "The address was not changed",
     "An update was still running."},
    {NoticeCode::address_unusable, "That address cannot be used",
     "It must start with http:// or https:// and have no spaces."},
    {NoticeCode::server_unusable, "That server address cannot be used",
     "It must start with http:// or https://."},
    {NoticeCode::user_name_empty, "The user name cannot be empty", nullptr},
    {NoticeCode::password_empty, "The password cannot be empty", nullptr},
    {NoticeCode::account_refused, "The account was not accepted",
     "Check the server address, the user name and the password."},
    {NoticeCode::update_not_started, "The update could not start", "Press Options to try again."},
    {NoticeCode::list_updated, "Channel list updated", nullptr, Body::line},
    {NoticeCode::too_many_channels, "This source has more channels than ProsperoTV holds", nullptr,
     Body::line},
    {NoticeCode::list_not_updated, "The channel list could not be updated", nullptr, Body::line},
    {NoticeCode::library_unreadable, "Library settings could not be opened", nullptr},
    {NoticeCode::import_failed, "A source could not be imported", nullptr},
    {NoticeCode::addresses_not_saved, "The addresses could not be saved", nullptr},
    {NoticeCode::address_listed, "This address is already in the list", nullptr},
    {NoticeCode::addresses_full, "A source keeps up to 16 addresses", nullptr},
    {NoticeCode::keep_one_address, "Keep at least one address turned on",
     "Turn on or add another address first."},
    {NoticeCode::finish_form, "Finish the open form first", nullptr},
    {NoticeCode::long_http_settings, "Edit long HTTP settings from the paired phone", nullptr},
    {NoticeCode::invalid_header, "Invalid HTTP header", nullptr},
    {NoticeCode::expiry_passed, "Account expiry date has passed", nullptr, Body::line},
    {NoticeCode::expiry_soon, "Account expires within a week", nullptr, Body::line},
    {NoticeCode::update_running_choose, "An update is running",
     "Wait for it to finish, then choose a source."},
    {NoticeCode::source_choice_not_saved, "The source choice could not be saved", nullptr},
    {NoticeCode::tv_server_unusable, "That TV server address cannot be used",
     "Enter its HTTP or HTTPS address, including its port when needed."},
    {NoticeCode::tv_server_not_saved, "The TV server details could not be saved",
     "Check the address and account details."},
    {NoticeCode::source_not_saved, "The source could not be saved", nullptr, Body::line},
    {NoticeCode::portal_unusable, "That portal address cannot be used",
     "Enter the provider's HTTP or HTTPS portal address."},
    {NoticeCode::mac_unusable, "That MAC code cannot be used",
     "Use the six pairs supplied by the provider, such as 00:1A:79:12:34:56."},
    {NoticeCode::continue_not_saved, "Continue watching could not be saved", nullptr},
    {NoticeCode::position_not_saved, "Playback position could not be saved", nullptr},
    {NoticeCode::sleep_finished, "Sleep timer finished", "Choose a channel to watch again."},
    {NoticeCode::usb_playlist_gone, "The USB playlist is no longer available", nullptr},
    {NoticeCode::parental_not_saved, "Parental settings could not be saved", nullptr},
    {NoticeCode::pin_required, "Parent PIN required",
     "Unlock parental controls in Settings first."},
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
};

template <class Code, std::size_t N> const Key<Code> *find(const Key<Code> (&table)[N], Code code)
{
    for (const auto &key : table)
        if (key.code == code)
            return &key;
    return nullptr;
}
const Composite *composite(ModelStatus code)
{
    for (const auto &entry : kComposite)
        if (entry.code == code)
            return &entry;
    return nullptr;
}
const NoticeKey *find(NoticeCode code)
{
    for (const auto &key : kNotice)
        if (key.code == code)
            return &key;
    return nullptr;
}

// The values in order, in place of %s, %u and %d, as snprintf put them.
std::string put(const char *wording, const std::vector<std::string> &args)
{
    if (args.empty())
        return wording;
    std::string text;
    std::size_t next = 0;
    for (const char *at = wording; *at; ++at)
        if (at[0] == '%' && at[1] == '%')
            text += *++at;
        else if (at[0] == '%' && (at[1] == 's' || at[1] == 'u' || at[1] == 'd'))
        {
            ++at;
            if (next < args.size())
                text += args[next++];
        }
        else
            text += *at;
    return text;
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
// The counted form; the other form when the value is not a number.
std::string counted(const char *one, const char *other, const std::string &value)
{
    const auto n = digits(value);
    return n ? locale::count(one, other, *n) : put(tr_plural(one, other, 100).c_str(), {value});
}
template <class Code> std::string said(const Key<Code> *key, const std::vector<std::string> &args)
{
    if (!key || !key->english)
        return {};
    if (args.empty() || key->arg == Arg::text)
        return put(tr(key->english), args);
    if (key->arg == Arg::count)
        return counted(key->english, key->other, args.front());
    auto values = args;
    values.front() = number(args.front());
    return put(tr(key->english), values);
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
    const auto *entry = composite(line.code);
    if (!entry)
    {
        auto text = said(find(kModel, line.code), line.args);
        for (const ModelStatus then : line.then)
            text += " " + status_text(then);
        return text;
    }
    std::string text;
    for (const Piece &piece : entry->pieces)
        switch (piece.kind)
        {
        case Piece::end:
            return text;
        case Piece::key:
            text += tr(piece.text);
            break;
        case Piece::plain:
            text += piece.text;
            break;
        case Piece::arg:
            if (piece.index < line.args.size())
                text += line.args[piece.index];
            break;
        case Piece::number:
            if (piece.index < line.args.size())
                text += number(line.args[piece.index]);
            break;
        case Piece::count:
            if (piece.index < line.args.size())
                text += counted(piece.text, piece.other, line.args[piece.index]);
            break;
        case Piece::inner:
            if (piece.index < line.inner.size())
                text += status_text(line.inner[piece.index]);
            break;
        }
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
            key->from == Body::arg       ? arg
            : key->from == Body::arg_key ? std::string(tr(arg.c_str()))
            : key->from == Body::line    ? line
            : key->body                  ? std::string(tr(key->body))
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
    return status_key(code) || composite(code);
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
        keys.push_back(key.english);
    for (const auto &entry : kComposite)
        for (const Piece &piece : entry.pieces)
            if (piece.kind == Piece::key)
                keys.push_back(piece.text);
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
    for (const auto &entry : kComposite)
        for (const Piece &piece : entry.pieces)
            if (piece.kind == Piece::count)
                plurals.emplace_back(piece.text, piece.other);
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
    const auto saved = discovering()        ? status_text(ModelStatus::search_discovering)
                       : discovery_missing_ ? locale::isolate(locale::number(discovery_missing_)) +
                                                  " " + status_text(ModelStatus::search_missing)
                                            : status_text(ModelStatus::search_offline);
    return saved + " / " + status_text(ModelStatus::search_movies) + ": " + state(search_movies_) +
           " / " + status_text(ModelStatus::search_shows) + ": " + state(search_shows_) + " / " +
           status_text(ModelStatus::search_guide) + ": " +
           status_text(guide_refreshing() ? ModelStatus::search_guide_loading
                       : guide().count()   ? ModelStatus::search_guide_saved
                                          : ModelStatus::search_guide_missing);
}
std::string Model::search_empty_text() const
{
    return status_text(search_empty());
}
std::string Model::source_check_status() const
{
    return status_text(check_message_) + " | " + status_text(ModelStatus::check_passed) + " " +
           locale::isolate(locale::number(check_passed_)) + " / " +
           status_text(ModelStatus::check_failed) + " " +
           locale::isolate(locale::number(check_failed_)) + " / " +
           status_text(ModelStatus::check_skipped) + " " +
           locale::isolate(locale::number(check_skipped_)) + " / " +
           status_text(ModelStatus::check_total) + " " +
           locale::isolate(locale::number(check_total_));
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
    return text.title + ": " + text.body;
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
