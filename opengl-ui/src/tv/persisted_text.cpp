// ProsperoTV - The words for texts saved in English, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/persisted_text.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_keys.hpp"
#include <charconv>

namespace ptv
{
namespace
{
struct SavedResult
{
    std::string_view saved;
    RecordingOutcome outcome;
};
constexpr SavedResult kSavedResults[] = {
    {saved::kStopping, RecordingOutcome::stopping},
    {saved::kMissed, RecordingOutcome::missed},
    {saved::kInterrupted, RecordingOutcome::interrupted},
    {saved::kParentalLocked, RecordingOutcome::parental_locked},
    {saved::kSourceRemoved, RecordingOutcome::source_removed},
    {saved::kReminderShown, RecordingOutcome::reminder_shown},
    {saved::kAnotherRecording, RecordingOutcome::another_recording},
    {saved::kCacheUnavailable, RecordingOutcome::cache_unavailable},
    {saved::kSourceChanged, RecordingOutcome::source_changed},
    {saved::kChannelRemoved, RecordingOutcome::channel_removed},
    {saved::kDriveUnavailable, RecordingOutcome::drive_unavailable},
    {saved::kRecording, RecordingOutcome::recording},
    {saved::kNotStarted, RecordingOutcome::not_started},
    {saved::kNoFile, RecordingOutcome::no_file},
    {saved::kPortalUnresolved, RecordingOutcome::portal_unresolved},
    {saved::kDriveStopped, RecordingOutcome::drive_stopped},
    {saved::kPartialKept, RecordingOutcome::partial_kept},
    {saved::kNetworkFailed, RecordingOutcome::network_failed},
    {saved::kStreamNotOpened, RecordingOutcome::stream_not_opened},
    {saved::kStreamEmpty, RecordingOutcome::stream_empty},
    {saved::kStreamWriteFailed, RecordingOutcome::write_failed},
    {saved::kFormatUnsupported, RecordingOutcome::format_unsupported},
    {saved::kStreamEnded, RecordingOutcome::stream_ended},
    // The container reader's own (ReadMedia); its others show as a generic failure.
    {"This HLS video could not be read.", RecordingOutcome::stream_not_opened},
    {"This MP4 or Matroska video could not be read.", RecordingOutcome::stream_not_opened},
    {"This video needs an H.264 or HEVC video track.", RecordingOutcome::format_unsupported},
    {"This video's resolution is not supported.", RecordingOutcome::format_unsupported},
    {"This video needs VP9 profile 0.", RecordingOutcome::format_unsupported},
    {"This video's timestamps are not supported.", RecordingOutcome::format_unsupported},
    {"This VP9 video packet is not supported.", RecordingOutcome::format_unsupported},
    {"The video download ended unexpectedly.", RecordingOutcome::stream_ended},
};

struct OutcomeText
{
    RecordingOutcome outcome;
    const char *english;
};
constexpr OutcomeText kOutcomes[] = {
    {RecordingOutcome::unknown, "Recording failed"},
    {RecordingOutcome::stopping, "Stopping recording"},
    {RecordingOutcome::missed, "Missed while the app was closed"},
    {RecordingOutcome::interrupted, "Interrupted when the app closed"},
    {RecordingOutcome::parental_locked, "Parental controls locked this program"},
    {RecordingOutcome::source_removed, "This source was removed"},
    {RecordingOutcome::reminder_shown, "Reminder shown"},
    {RecordingOutcome::another_recording, "Another recording is running"},
    {RecordingOutcome::cache_unavailable, "The source cache is unavailable"},
    {RecordingOutcome::source_changed, "The source changed since this program was scheduled"},
    {RecordingOutcome::channel_removed, "This source or channel was removed"},
    {RecordingOutcome::drive_unavailable, "The selected USB drive is unavailable"},
    {RecordingOutcome::recording, "Recording"},
    {RecordingOutcome::not_started, "Recording could not start"},
    {RecordingOutcome::no_file, "Cannot create recording on the USB drive"},
    {RecordingOutcome::portal_unresolved, "The portal recording address could not be resolved"},
    {RecordingOutcome::drive_stopped,
     "USB recording stopped: drive disconnected, full, or file size limit reached"},
    {RecordingOutcome::partial_kept, "Recording failed; a partial file was retained"},
    {RecordingOutcome::network_failed, "Recording network initialization failed"},
    {RecordingOutcome::stream_not_opened, "The recording stream could not be opened"},
    {RecordingOutcome::stream_empty, "The recording stream returned no media"},
    {RecordingOutcome::write_failed, "The stream or USB recording write failed"},
    {RecordingOutcome::format_unsupported, "This stream format cannot be recorded"},
    {RecordingOutcome::stream_ended, "The stream ended before the recording finished"},
};

struct SavedHostError
{
    std::string_view saved;
    HostErrorCode code;
};
constexpr SavedHostError kSavedHostErrors[] = {
    {saved::kEmptyAnswer, HostErrorCode::empty_answer},
    {saved::kNotAServer, HostErrorCode::not_a_server},
    {saved::kNameNotFound, HostErrorCode::name_not_found},
    {saved::kConnectionRefused, HostErrorCode::connection_refused},
    {saved::kTimedOut, HostErrorCode::timed_out},
    {saved::kSecureFailed, HostErrorCode::secure_failed},
    {saved::kDropped, HostErrorCode::dropped},
    {saved::kRedirectLoop, HostErrorCode::redirect_loop},
    {saved::kSignInRefused, HostErrorCode::sign_in_refused},
};
struct NumberedHostError
{
    saved::Numbered saved;
    HostErrorCode code;
};
constexpr NumberedHostError kNumberedHostErrors[] = {
    {saved::kServerError, HostErrorCode::server_error},
    {saved::kNotFound, HostErrorCode::not_found},
    {saved::kRefused, HostErrorCode::request_refused},
    {saved::kConnectionFailed, HostErrorCode::connection_failed},
    {saved::kFailed, HostErrorCode::failed},
};

struct HostErrorText
{
    HostErrorCode code;
    const char *english;
};
constexpr HostErrorText kHostErrors[] = {
    {HostErrorCode::unknown, "Couldn't reach the server"},
    {HostErrorCode::empty_answer, "empty answer"},
    {HostErrorCode::not_a_server, "not a server answer"},
    {HostErrorCode::name_not_found, "server name not found"},
    {HostErrorCode::connection_refused, "connection refused"},
    {HostErrorCode::timed_out, "timed out"},
    {HostErrorCode::secure_failed, "secure connection failed"},
    {HostErrorCode::dropped, "connection dropped"},
    {HostErrorCode::redirect_loop, "redirect loop"},
    {HostErrorCode::sign_in_refused, "Couldn't sign in"},
    {HostErrorCode::request_refused, "The server refused the request"},
    {HostErrorCode::server_error, "The server has a problem"},
    {HostErrorCode::not_found, "Not found on the server"},
    {HostErrorCode::connection_failed, "The connection failed"},
    {HostErrorCode::failed, "The connection failed"},
};

// The names the app gives, by slot and by kind; the names of products are the same everywhere.
constexpr const char *kSlots[] = {"No source", "Custom playlist", "Xtream Codes account",
                                  "MAC-code portal"};
constexpr const char *kKinds[] = {"", "Playlist %s", "Xtream account %s", "MAC-code portal %s", "",
                                  ""};
static_assert(std::size(kSlots) == std::size(saved::kSlotNames));
static_assert(std::size(kKinds) == std::size(saved::kKindNames));
} // namespace

RecordingOutcome outcome_of(std::string_view saved)
{
    for (const auto &known : kSavedResults)
        if (known.saved == saved)
            return known.outcome;
    return RecordingOutcome::unknown;
}
std::string file_name_text(std::string_view path)
{
    return locale::isolate(std::string(path.substr(path.find_last_of('/') + 1)));
}
std::string job_result_text(int state, std::string_view saved)
{
    if (saved.empty())
        return {};
    const auto outcome = outcome_of(saved);
    if (state == 2 && outcome != RecordingOutcome::reminder_shown)
        return locale::fill(tr("Recorded: %s"),
                            {std::string(saved.substr(saved.find_last_of('/') + 1))});
    for (const auto &text : kOutcomes)
        if (text.outcome == outcome)
            return tr(text.english);
    return {};
}

HostError host_error_of(std::string_view saved)
{
    for (const auto &known : kSavedHostErrors)
        if (known.saved == saved)
            return {known.code, 0};
    for (const auto &[text, code] : kNumberedHostErrors)
    {
        if (saved.size() <= text.before.size() + text.after.size() ||
            !saved.starts_with(text.before) || !saved.ends_with(text.after))
            continue;
        const auto digits =
            saved.substr(text.before.size(), saved.size() - text.before.size() - text.after.size());
        int number = 0;
        const auto read = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        // Only as the app writes it: no "007", no space.
        if (read.ec == std::errc{} && text.with(number) == saved)
            return {code, number};
    }
    return {};
}
std::string host_error_text(std::string_view saved)
{
    if (saved.empty())
        return {};
    auto error = host_error_of(saved);
    // A 403 can also be a blocked address or player.
    if (error.code == HostErrorCode::request_refused && error.number == 401)
        error.code = HostErrorCode::sign_in_refused;
    for (const auto &text : kHostErrors)
        if (text.code == error.code)
            return tr(text.english);
    return {};
}

std::string source_display_name(std::int64_t id, int kind, const std::string &name)
{
    // Its own ID and kind: a name brought from another console or typed is its owner's.
    if (id < 1 || kind < 0 || kind >= static_cast<int>(std::size(kKinds)) ||
        name != saved::source_name(id, kind))
        return name;
    if (id >= 1 && id <= static_cast<std::int64_t>(std::size(kSlots)) && kind == id - 1)
        return tr(kSlots[id - 1]);
    return *kKinds[kind] ? locale::fill(tr(kKinds[kind]), {"#" + std::to_string(id)}) : name;
}
std::string source_display_name(const SavedSource &source)
{
    return source_display_name(source.id, source.kind, source.name);
}
} // namespace ptv
