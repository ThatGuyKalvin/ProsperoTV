// ProsperoTV - English the app saves: every build reads these bytes back, so they never change.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

// persisted_text.cpp and title_text.cpp word them; a new text needs a code there.
namespace ptv::saved
{
// ---- how a scheduled job ended: jobs.result ----
inline constexpr std::string_view kStopping = "Stopping recording";
inline constexpr std::string_view kMissed = "Missed while the app was closed";
inline constexpr std::string_view kInterrupted = "Interrupted when the app closed";
inline constexpr std::string_view kParentalLocked = "Parental controls locked this programme";
inline constexpr std::string_view kSourceRemoved = "This source was removed";
inline constexpr std::string_view kReminderShown = "Reminder shown";
inline constexpr std::string_view kAnotherRecording = "Another recording is running";
inline constexpr std::string_view kCacheUnavailable = "The source cache is unavailable";
inline constexpr std::string_view kSourceChanged =
    "The source changed since this programme was scheduled";
inline constexpr std::string_view kChannelRemoved = "This source or channel was removed";
inline constexpr std::string_view kDriveUnavailable = "The selected USB drive is unavailable";
inline constexpr std::string_view kRecording = "Recording";
inline constexpr std::string_view kNotStarted = "Recording could not start";
inline constexpr std::string_view kNoFile = "Cannot create recording on the USB drive";
inline constexpr std::string_view kPortalUnresolved =
    "The portal recording address could not be resolved";
inline constexpr std::string_view kDriveStopped =
    "USB recording stopped: drive disconnected, full, or file size limit reached";
inline constexpr std::string_view kPartialKept = "Recording failed; a partial file was retained";
inline constexpr std::string_view kNetworkFailed = "Recording network initialization failed";
inline constexpr std::string_view kStreamNotOpened = "The recording stream could not be opened";
inline constexpr std::string_view kStreamEmpty = "The recording stream returned no media";
inline constexpr std::string_view kStreamWriteFailed = "The stream or USB recording write failed";
inline constexpr std::string_view kFormatUnsupported = "This stream format cannot be recorded";
inline constexpr std::string_view kStreamEnded = "The stream ended before the recording finished";

// The app's own; a recording can also end with the container reader's words (iptv::ReadMedia).
inline constexpr std::string_view kResults[] = {
    kStopping,          kMissed,           kInterrupted,
    kParentalLocked,    kSourceRemoved,    kReminderShown,
    kAnotherRecording,  kCacheUnavailable, kSourceChanged,
    kChannelRemoved,    kDriveUnavailable, kRecording,
    kNotStarted,        kNoFile,           kPortalUnresolved,
    kDriveStopped,      kPartialKept,      kNetworkFailed,
    kStreamNotOpened,   kStreamEmpty,      kStreamWriteFailed,
    kFormatUnsupported, kStreamEnded};
inline constexpr bool is_result(std::string_view text)
{
    for (const auto known : kResults)
        if (text == known)
            return true;
    return false;
}

// ---- why a server address failed: source_hosts.last_error ----
inline constexpr std::string_view kEmptyAnswer = "empty answer";
inline constexpr std::string_view kNotAServer = "not a server answer";
inline constexpr std::string_view kNameNotFound = "server name not found";
inline constexpr std::string_view kConnectionRefused = "connection refused";
inline constexpr std::string_view kTimedOut = "timed out";
inline constexpr std::string_view kSecureFailed = "secure connection failed";
inline constexpr std::string_view kDropped = "connection dropped";
inline constexpr std::string_view kRedirectLoop = "redirect loop";
inline constexpr std::string_view kSignInRefused = "Sign-in refused";
// One with a number in it.
struct Numbered
{
    std::string_view before, after;
    std::string with(int number) const
    {
        return std::string(before) + std::to_string(number) + std::string(after);
    }
};
inline constexpr Numbered kServerError{"server error ", ""};
inline constexpr Numbered kNotFound{"not found (", ")"};
inline constexpr Numbered kRefused{"Refused (", ")"};
inline constexpr Numbered kConnectionFailed{"connection failed (", ")"};
inline constexpr Numbered kFailed{"failed (", ")"};

// ---- the name of a source its owner did not name: sources.name ----
inline constexpr std::string_view kSlotNames[] = {"No source", "Custom playlist",
                                                  "Xtream Codes account", "MAC-code portal"};
// By SavedSource::kind.
inline constexpr std::string_view kKindNames[] = {
    "", "Playlist", "Xtream account", "MAC-code portal", "HDHomeRun", "Tvheadend"};
// The original slots keep their own names; others are numbered by ID.
inline std::string source_name(std::int64_t id, int kind)
{
    if (id >= 1 && id <= static_cast<std::int64_t>(std::size(kSlotNames)) && kind == id - 1)
        return std::string(kSlotNames[id - 1]);
    if (kind < 0 || kind >= static_cast<int>(std::size(kKindNames)))
        return {};
    return std::string(kKindNames[kind]) + " #" + std::to_string(id);
}

// ---- an account's film or show in no category of the provider's: its group ----
inline constexpr std::string_view kOtherGroup = "Other";

// ---- an account's episodes: the group and name in the saved list and Continue watching ----
inline constexpr std::string_view kSeason = "Season ";
inline constexpr std::string_view kEpisode = "Episode ";
inline constexpr std::string_view kAfterEpisode = " \xC2\xB7 "; // then the provider's title
inline constexpr std::string_view kAfterShow = " / ";           // between the show and its episode
inline std::string season_name(unsigned season)
{
    return std::string(kSeason) + std::to_string(season);
}
inline std::string episode_name(unsigned episode, std::string_view title)
{
    return std::string(kEpisode) + std::to_string(episode) + std::string(kAfterEpisode) +
           std::string(title);
}
} // namespace ptv::saved
