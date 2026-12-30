// ProsperoTV - The words for status and notice codes, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/status_text.hpp"
#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/vod.hpp"

namespace ptv
{
namespace
{
template <class Code> struct Key
{
    Code code;
    const char *english;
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
    {VodStatus::first_titles, "The first %u titles of a longer list"},
    {VodStatus::saving_films, "Saving %s films…"},
    {VodStatus::saving_shows, "Saving %s TV shows…"},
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
    {VodStatus::downloading_films_count, "Downloading films: %s so far"},
    {VodStatus::downloading_shows_count, "Downloading TV shows: %s so far"},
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
    {ModelStatus::guide_not_saved, "Guide loaded, but could not be saved."},
    {ModelStatus::guide_failed_saved, "Guide update failed. Showing the saved programmes."},
    {ModelStatus::guide_failed, "The programme guide could not be downloaded."},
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
};

// Where a notice's body comes from.
enum class Body : std::uint8_t
{
    key,     // its own key, or nothing
    arg,     // the first value, as it is
    arg_key, // the first value, translated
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
};

template <class Code, std::size_t N> const char *find(const Key<Code> (&table)[N], Code code)
{
    for (const auto &key : table)
        if (key.code == code)
            return key.english;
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
template <class Code>
std::string said(const char *english, Code code, const std::vector<std::string> &args)
{
    return code == Code::none || !english ? std::string{} : put(tr(english), args);
}
} // namespace

std::string status_text(VodStatus code, const std::vector<std::string> &args)
{
    return said(status_key(code), code, args);
}
std::string status_text(ModelStatus code, const std::vector<std::string> &args)
{
    return said(status_key(code), code, args);
}
NoticeText notice_text(const Notice &notice)
{
    if (notice.code == NoticeCode::text)
        return {notice.title, notice.body};
    const auto *key = find(notice.code);
    if (!key)
        return {};
    const std::string arg = notice.args.empty() ? std::string{} : notice.args.front();
    return {tr(key->title), key->from == Body::arg       ? arg
                            : key->from == Body::arg_key ? std::string(tr(arg.c_str()))
                            : key->body                  ? std::string(tr(key->body))
                                                         : std::string{}};
}

const char *status_key(VodStatus code)
{
    return find(kVod, code);
}
const char *status_key(ModelStatus code)
{
    return find(kModel, code);
}
const char *notice_key(NoticeCode code, bool body)
{
    const auto *key = find(code);
    return !key ? nullptr : body ? key->body : key->title;
}
std::vector<const char *> status_keys()
{
    std::vector<const char *> keys;
    for (const auto &key : kVod)
        keys.push_back(key.english);
    for (const auto &key : kModel)
        keys.push_back(key.english);
    for (const auto &key : kNotice)
        for (const char *english : {key.title, key.body})
            if (english)
                keys.push_back(english);
    return keys;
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
                       : discovery_missing_ ? std::to_string(discovery_missing_) + " " +
                                                  status_text(ModelStatus::search_missing)
                                            : status_text(ModelStatus::search_offline);
    return saved + " / " + status_text(ModelStatus::search_movies) + ": " + state(search_movies_) +
           " / " + status_text(ModelStatus::search_shows) + ": " + state(search_shows_) + " / " +
           status_text(ModelStatus::search_guide) + ": " +
           status_text(guide_refreshing() ? ModelStatus::search_guide_loading
                       : guide_.count()   ? ModelStatus::search_guide_saved
                                          : ModelStatus::search_guide_missing);
}
std::string Model::search_empty_text() const
{
    return status_text(search_empty());
}
std::string Model::source_check_status() const
{
    return status_text(check_message_) + " | " + status_text(ModelStatus::check_passed) + " " +
           std::to_string(check_passed_) + " / " + status_text(ModelStatus::check_failed) + " " +
           std::to_string(check_failed_) + " / " + status_text(ModelStatus::check_skipped) + " " +
           std::to_string(check_skipped_) + " / " + status_text(ModelStatus::check_total) + " " +
           std::to_string(check_total_);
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
std::string Model::take_programme_notice()
{
    auto notice = programme_notice();
    programme_notice_.reset();
    return notice;
}
} // namespace ptv
