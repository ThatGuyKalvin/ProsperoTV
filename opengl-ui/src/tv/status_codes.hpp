// ProsperoTV - What the app has to say, as codes: status_text.cpp words them.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ptv
{
enum class Level : std::uint8_t
{
    ready,
    busy,
    warning,
    error,
};

// The on-demand library's line under its list.
enum class VodStatus : std::uint8_t
{
    none, // says nothing
    choose_kind,
    choose_source,
    playlist_empty,
    playlist_titles,
    provider_empty,
    saved_list,
    not_started,
    showing_saved,
    up_to_date,
    not_saved,
    first_titles, // the count
    saving_films, // the count
    saving_shows, // the count
    saving_list,
    wait_stopping,
    wait_saving,
    wait_channels,
    wait_guide,
    wait_other,
    reading_films,
    reading_list,
    reading_shows,
    loading_details,
    downloading_episodes,
    downloading_films,
    downloading_shows,
    downloading_films_count, // the count
    downloading_shows_count, // the count
    // Why a list or a title's details did not come.
    no_account,
    list_failed,
    no_connection,
    details_failed,
    details_full,
    count,
};

enum class ModelStatus : std::uint8_t
{
    none, // says nothing
    // The programme guide.
    guide_not_started,
    guide_no_matches,
    guide_truncated,
    guide_up_to_date,
    guide_not_saved,
    guide_failed_saved,
    guide_failed,
    guide_none,
    guide_downloading,
    // The source check.
    check_idle,
    checking,
    check_stopped,
    check_not_saved,
    check_stopped_playback,
    check_stopped_refresh,
    check_stopped_source,
    check_stopped_recording,
    check_refused,
    check_no_worker,
    check_finished,
    check_passed,
    check_failed,
    check_skipped,
    check_total,
    // Search.
    search_waiting_channels,
    search_unavailable,
    search_discovering,
    search_missing, // after the count
    search_offline,
    search_movies,
    search_shows,
    search_guide,
    search_guide_loading,
    search_guide_saved,
    search_guide_missing,
    search_prompt,
    search_wait_channels,
    search_wait_both,
    search_wait_films,
    search_wait_shows,
    search_wait_sources,
    search_wait_guide,
    search_no_matches,
    count,
};

enum class NoticeCode : std::uint8_t
{
    text, // the notice's own title and body, said as they are
    check_unavailable,
    check_not_saved,
    programme_not_started,
    no_catch_up,
    guide_url_not_saved,
    guide_match_not_saved,
    home_loading_episodes,
    home_channel_unavailable,
    home_episode_unavailable,
    schedule_locked,
    no_usb_drive,
    schedule_not_saved,
    recording_scheduled,
    reminder_set,
    recording_stopping,
    programme_job_removed,
    recording_saved,    // the recorder's result, translated as a key
    recording_failed,   // the recorder's result, translated as a key
    programme_starting, // the title
    recording_conflict, // the title
    recording_drive_missing,
    recording_started,     // the title
    recording_not_started, // the title
    count,
};

// A line to show: its code, how it reads, and the values put into its wording.
template <class Code> struct StatusLine
{
    Code code{};
    Level level = Level::ready;
    std::vector<std::string> args{};
    std::vector<Code> then{}; // lines said after it, each after a space
};
} // namespace ptv
