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
    guide_saved,
    guide_not_saved,
    guide_failed_saved,
    guide_failed,
    guide_unreadable, // the saved guide's read did not start, three times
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
    // The channel list and its source.
    verbatim,     // the value, as it is
    saved_source, // a source's saved name, its ID and kind
    starting,
    no_source,
    saved_copy,
    loading,
    updating,
    update_failed,
    up_to_date,
    not_saved,
    no_channels,
    source_playlist,
    source_xtream,
    source_portal,
    source_hdhomerun,
    source_tvheadend,
    source_none,
    no_channels_yet,
    not_refreshed,
    add_source,
    showing_saved_copy,
    copy_fresh,
    copy_stale,
    downloading_list,
    first_download,
    update_not_started_yet,
    wait_saving,
    wait_stopping,
    using_source,     // the source's name, as a line
    now_using_source, // the same
    saved_while_downloading,
    nothing_saved_downloading,
    downloading_source, // the source's name, as a line
    saved_meanwhile,
    first_time,
    update_not_started,
    try_again,
    update_not_started_retry,
    downloaded_not_saved,
    detail_saved,     // the count; the source's name, as a line
    detail_not_saved, // the count
    update_failed_title,
    update_failed_detail, // the count; the problem, as a line
    list_not_downloaded,
    showing_saved_list,
    downloading_first,
    channel_count, // the count
    showing_first, // the count
    // Why a channel list did not come.
    problem_network,
    problem_no_playable, // the entries skipped
    problem_http,        // the HTTP status
    problem_timeout,
    problem_too_large,
    problem_address,
    problem_redirect,
    problem_stopped,
    problem_unreachable, // the native error
    problem_refused,     // problem_http as the interface says it: the code is logged
    problem_no_answer,   // problem_unreachable as the interface says it
    // A channel that would not play.
    failure_channel,
    failure_offline,
    // Notices' bodies.
    expiry_detail, // the source's name
    already_saved, // the other source's name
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
    schedules_not_opened,
    parental_unreadable,
    keyboard_unavailable,
    last_channel_not_saved,
    update_running_source,
    choice_not_saved,
    now_using, // the title is the line
    update_running_edit,
    server_unusable,
    update_not_started,
    list_updated,      // the body is the line
    too_many_channels, // the body is the line
    list_not_updated,  // the body is the line
    library_unreadable,
    import_failed,
    addresses_not_saved,
    address_listed,
    addresses_full,
    keep_one_address,
    finish_form,
    long_http_settings,
    expiry_passed, // the body is the line
    expiry_soon,   // the body is the line
    update_running_choose,
    source_choice_not_saved,
    tv_server_not_saved,
    source_not_saved, // the body is the line, if any
    continue_not_saved,
    position_not_saved,
    sleep_finished,
    usb_playlist_gone,
    parental_not_saved,
    pin_required,
    parental_restore,
    pin_attempts,
    parental_locked,
    kids_needs_pin,
    pin_length,
    pin_unlocked,
    pin_saved,
    pin_refused,
    picture_closing,
    saving_channel_list,
    categories_locked,
    pin_mismatch,
    // Why a form's step was refused: said in its keyboard's title, so each is short.
    field_needs_scheme,
    field_bad_address,
    field_needs_user,
    field_needs_password,
    field_check_account,
    field_bad_mac,
    field_bad_header,
    field_already_saved,
    field_check_details,
    field_wait_update,
    field_not_saved,
    field_listed,
    field_full,
    count,
};

// A line to show: its code, how it reads, and the values put into its wording.
// A count is plain digits (std::to_string); status_text groups it in the interface's language.
template <class Code> struct StatusLine
{
    Code code{};
    Level level = Level::ready;
    std::vector<std::string> args{};
    std::vector<Code> then{};        // lines said after it, each after a space
    std::vector<StatusLine> inner{}; // lines its wording puts in, as values are
};
template <class Code>
StatusLine<Code> say(Code code, std::vector<std::string> args = {},
                     std::vector<StatusLine<Code>> inner = {})
{
    return {code, Level::ready, std::move(args), {}, std::move(inner)};
}
} // namespace ptv
