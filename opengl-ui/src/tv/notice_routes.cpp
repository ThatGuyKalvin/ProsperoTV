// ProsperoTV - The NoticeCode -> pattern table.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/notice_routes.hpp"

#include <array>

namespace ptv
{
namespace
{
using C = NoticeCode;
using P = Pattern;
using T = ToastCode;
using F = FieldId;

constexpr NoticeRoute field(C code, F id)
{
    return {code, P::field, T::count, id};
}
constexpr NoticeRoute toast(C code, T toast, bool only_asked = false)
{
    return {code, P::toast, toast, F::none, only_asked};
}

// In NoticeCode order, one row each (NoticeRoutes.EveryCodeHasAPattern).
constexpr std::array<NoticeRoute, static_cast<std::size_t>(C::count)> kRoutes = {{
    {C::text, P::log_only},
    {C::check_unavailable, P::dialog},
    {C::check_not_saved, P::dialog},
    {C::programme_not_started, P::dialog},
    {C::no_catch_up, P::dialog},
    {C::guide_url_not_saved, P::dialog},
    {C::guide_match_not_saved, P::dialog},
    {C::home_loading_episodes, P::element_spinner},
    {C::home_channel_unavailable, P::dialog},
    {C::home_episode_unavailable, P::dialog},
    {C::schedule_locked, P::dialog},
    {C::no_usb_drive, P::dialog},
    {C::schedule_not_saved, P::dialog},
    toast(C::recording_scheduled, T::recording_scheduled),
    toast(C::reminder_set, T::reminder_set),
    toast(C::recording_stopping, T::recording_stopping),
    toast(C::programme_job_removed, T::job_removed),
    {C::recording_saved, P::log_only}, // on the recording's row in the guide
    {C::recording_failed, P::dialog_choose},
    {C::programme_starting, P::dialog_watch},
    {C::recording_conflict, P::dialog_choose},
    {C::recording_drive_missing, P::dialog_choose},
    {C::recording_started, P::log_only},
    {C::recording_not_started, P::dialog_choose},
    {C::schedules_not_opened, P::sources_row},
    {C::parental_unreadable, P::log_only}, // it falls back to locked
    {C::keyboard_unavailable, P::dialog},
    {C::last_channel_not_saved, P::log_only},
    {C::update_running_source, P::in_place},
    {C::choice_not_saved, P::dialog},
    toast(C::now_using, T::now_using),
    {C::update_running_edit, P::in_place},
    field(C::server_unusable, F::source_host), // a form's own is field_bad_address
    {C::update_not_started, P::sources_row},
    toast(C::list_updated, T::list_updated, true),
    {C::too_many_channels, P::sources_row},
    {C::list_not_updated, P::sources_row},
    {C::library_unreadable, P::sources_row},
    {C::import_failed, P::sources_row},
    {C::addresses_not_saved, P::dialog},
    field(C::address_listed, F::source_host),
    field(C::addresses_full, F::source_host),
    field(C::keep_one_address, F::source_host),
    {C::finish_form, P::in_place},
    {C::long_http_settings, P::in_place},
    {C::expiry_passed, P::sources_row},
    {C::expiry_soon, P::sources_row},
    {C::update_running_choose, P::in_place},
    {C::source_choice_not_saved, P::dialog},
    {C::tv_server_not_saved, P::dialog},
    {C::source_not_saved, P::dialog},
    {C::continue_not_saved, P::log_only},
    {C::position_not_saved, P::log_only},
    toast(C::sleep_finished, T::sleep_timer_ended),
    {C::usb_playlist_gone, P::dialog},
    {C::parental_not_saved, P::dialog},
    {C::pin_required, P::dialog_unlock},
    {C::parental_restore, P::dialog},
    {C::pin_attempts, P::dialog},
    toast(C::parental_locked, T::parental_on),
    {C::kids_needs_pin, P::dialog},
    field(C::pin_length, F::parent_pin),
    toast(C::pin_unlocked, T::parental_off),
    toast(C::pin_saved, T::pin_saved),
    field(C::pin_refused, F::parent_pin),
    {C::picture_closing, P::in_place},
    {C::saving_channel_list, P::log_only},
    {C::categories_locked, P::log_only}, // it falls back to locked
    field(C::pin_mismatch, F::parent_pin),
    // A form's refusals (FormFlow::reasons): the step's field, never a notice of their own.
    field(C::field_needs_scheme, F::form_step),
    field(C::field_bad_address, F::form_step),
    field(C::field_needs_user, F::form_step),
    field(C::field_needs_password, F::form_step),
    field(C::field_check_account, F::form_step),
    field(C::field_bad_mac, F::form_step),
    field(C::field_bad_header, F::form_step),
    field(C::field_already_saved, F::form_step),
    field(C::field_check_details, F::form_step),
    field(C::field_wait_update, F::form_step),
    field(C::field_not_saved, F::form_step),
    field(C::field_listed, F::form_step),
    field(C::field_full, F::form_step),
}};

constexpr bool in_order()
{
    for (std::size_t i = 0; i < kRoutes.size(); ++i)
        if (static_cast<std::size_t>(kRoutes[i].code) != i)
            return false;
    return true;
}
static_assert(in_order(), "kRoutes is in NoticeCode order, one row per code");

} // namespace

const NoticeRoute &notice_route(NoticeCode code)
{
    const auto index = static_cast<std::size_t>(code);
    return kRoutes[index < kRoutes.size() ? index : 0];
}

std::span<const NoticeRoute> notice_routes()
{
    return kRoutes;
}

const char *pattern_name(Pattern pattern)
{
    switch (pattern)
    {
    case Pattern::field:
        return "field";
    case Pattern::in_place:
        return "in place";
    case Pattern::dialog:
        return "dialog";
    case Pattern::dialog_watch:
        return "dialog with Watch";
    case Pattern::dialog_choose:
        return "dialog with Choose";
    case Pattern::dialog_unlock:
        return "dialog with Unlock";
    case Pattern::sources_row:
        return "sources row";
    case Pattern::log_only:
        return "log only";
    case Pattern::toast:
        return "toast";
    case Pattern::element_spinner:
        return "spinner";
    }
    return "?";
}

} // namespace ptv
