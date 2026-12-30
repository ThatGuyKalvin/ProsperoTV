// ProsperoTV - The words for texts saved in English, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/source_record.hpp"
#include <cstdint>
#include <string>
#include <string_view>

namespace ptv
{
// How a scheduled job ended, from its saved result.
enum class RecordingOutcome : std::uint8_t
{
    unknown, // none of the app's: a finished recording's path, or another build's text
    stopping,
    missed,
    interrupted,
    parental_locked,
    source_removed,
    reminder_shown,
    another_recording,
    cache_unavailable,
    source_changed,
    channel_removed,
    drive_unavailable,
    recording,
    not_started,
    no_file,
    portal_unresolved,
    drive_stopped,
    partial_kept,
    network_failed,
    stream_not_opened,
    stream_empty,
    write_failed,
    format_unsupported,
    stream_ended,
    count,
};
RecordingOutcome outcome_of(std::string_view saved);
// A job's saved result, worded; its state tells a finished recording's path from a failure.
std::string job_result_text(int state, std::string_view saved);
// A path's last part, to show as it is.
std::string file_name_text(std::string_view path);

// Why a server address failed.
enum class HostErrorCode : std::uint8_t
{
    unknown,
    empty_answer,
    not_a_server,
    name_not_found,
    connection_refused,
    timed_out,
    secure_failed,
    dropped,
    redirect_loop,
    sign_in_refused,
    request_refused,
    server_error,
    not_found,
    connection_failed,
    failed,
    count,
};
struct HostError
{
    HostErrorCode code = HostErrorCode::unknown;
    int number = 0; // the HTTP status or the network's error; for the log, not shown
};
HostError host_error_of(std::string_view saved);
std::string host_error_text(std::string_view saved);

// A source's name to show: one the app gave it, worded; its owner's as it is. Never to save.
std::string source_display_name(std::int64_t id, int kind, const std::string &name);
std::string source_display_name(const SavedSource &source);
} // namespace ptv
