// ProsperoTV - Which pattern says each notice: the NoticeCode -> pattern table.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/status_codes.hpp"

#include <cstdint>
#include <span>

namespace ptv
{

// The lightest pattern that works (docs/UX_GUIDELINES.md, "Messaging").
enum class Pattern : std::uint8_t
{
    field,           // on the form field it refuses
    in_place,        // the control shows its state (busy, disabled, a subtitle): no message
    dialog,          // the viewer's own action failed and they must know: Back
    dialog_watch,    // Watch and Back
    dialog_choose,   // Choose and Back
    dialog_unlock,   // Unlock and Back: the action needs the parent PIN
    sources_row,     // on Sources, plus the corner by its rules
    log_only,        // background work the viewer did not ask for; the next try retries
    toast,           // confirms the viewer's own action
    element_spinner, // a spinner on what was pressed (3i2's LoadTimer)
};

// Toasts confirm the viewer's own action only.
enum class ToastCode : std::uint8_t
{
    added_favorite,
    removed_favorite,
    source_removed,
    folder_deleted,
    reminder_set,
    recording_scheduled,
    recording_stopping,
    job_removed,
    backup_saved,
    backup_restored,
    imported,
    report_saved,
    parental_on,
    parental_off,
    pin_saved,
    sleep_timer_ended,
    now_using, // the source's name is the line
    list_updated,
    search_cleared,
    update_canceled,
    phone_connected,
    phones_forgotten,
    count,
};

// Fields that show a field message.
enum class FieldId : std::uint8_t
{
    none,
    form_step,   // a source form's step
    source_host, // the focused server address on Sources
    parent_pin,  // the PIN keyboard: said in its title
};

struct NoticeRoute
{
    NoticeCode code;
    Pattern pattern;
    ToastCode toast = ToastCode::count; // Pattern::toast
    FieldId field = FieldId::none;      // Pattern::field
    bool only_asked = false;            // a toast only when the viewer asked (Refresh)
};

const NoticeRoute &notice_route(NoticeCode code);
// Every code's row, in code order: for the tests.
std::span<const NoticeRoute> notice_routes();
const char *pattern_name(Pattern pattern);

} // namespace ptv
