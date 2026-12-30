// ProsperoTV - A source's form: its steps in order, one keyboard request at a time.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/form_flow.hpp"

#include <algorithm>
#include <utility>

namespace ptv
{
namespace
{
constexpr TextField kPlaylist[] = {TextField::source_url};
constexpr TextField kXtream[] = {TextField::xtream_server, TextField::xtream_user,
                                 TextField::xtream_password};
constexpr TextField kPortal[] = {TextField::portal_url, TextField::portal_mac};
constexpr TextField kHdHomeRun[] = {TextField::tv_address};
constexpr TextField kTvheadend[] = {TextField::tv_address, TextField::tv_user,
                                    TextField::tv_password};
constexpr TextField kHttp[] = {TextField::http_user_agent, TextField::http_referrer,
                               TextField::http_header};
constexpr TextField kServerAddress[] = {TextField::server_address};

struct Steps
{
    const TextField *fields;
    unsigned count;
};

template <unsigned N> constexpr Steps steps_of(const TextField (&fields)[N])
{
    return {fields, N};
}

Steps steps_of(FormKind kind)
{
    switch (kind)
    {
    case FormKind::playlist:
        return steps_of(kPlaylist);
    case FormKind::xtream:
        return steps_of(kXtream);
    case FormKind::portal:
        return steps_of(kPortal);
    case FormKind::hdhomerun:
        return steps_of(kHdHomeRun);
    case FormKind::tvheadend:
        return steps_of(kTvheadend);
    case FormKind::http:
        return steps_of(kHttp);
    case FormKind::server_address:
        break;
    }
    return steps_of(kServerAddress);
}

const std::string kEmpty;

bool same_form(const FormFlow::Draft &draft, FormKind kind, std::int64_t source,
               const std::string &target)
{
    return draft.kind == kind && draft.source == source && draft.target == target;
}

struct Label
{
    TextField field;
    const char *key;
};
// Before a refusal's reason in the keyboard's title: short, so both fit.
constexpr Label kLabels[] = {
    {TextField::source_url, "Playlist"},    {TextField::xtream_server, "Server"},
    {TextField::xtream_user, "User name"},  {TextField::xtream_password, "Password"},
    {TextField::portal_url, "Portal"},      {TextField::portal_mac, "MAC code"},
    {TextField::tv_address, "Address"},     {TextField::tv_user, "User name"},
    {TextField::tv_password, "Password"},   {TextField::http_user_agent, "User agent"},
    {TextField::http_referrer, "Referrer"}, {TextField::http_header, "Header"},
    {TextField::server_address, "Server"},
};

using N = NoticeCode;
constexpr N kPlaylistReasons[] = {N::field_needs_scheme, N::field_bad_address, N::field_wait_update,
                                  N::field_already_saved, N::field_not_saved};
constexpr N kAddressReasons[] = {N::field_needs_scheme, N::field_bad_address,
                                 N::field_already_saved};
constexpr N kTvReasons[] = {N::field_needs_scheme, N::field_bad_address, N::field_check_details,
                            N::field_already_saved, N::field_not_saved};
constexpr N kUserReasons[] = {N::field_needs_user};
constexpr N kPasswordReasons[] = {N::field_needs_password, N::field_check_account,
                                  N::field_not_saved};
constexpr N kMacReasons[] = {N::field_bad_mac, N::field_not_saved};
constexpr N kSavedReasons[] = {N::field_not_saved};
constexpr N kHeaderReasons[] = {N::field_bad_header, N::field_already_saved, N::field_not_saved};
constexpr N kServerReasons[] = {N::field_needs_scheme, N::field_bad_address, N::field_listed,
                                N::field_full};
} // namespace

const char *FormFlow::label(TextField field)
{
    for (const auto &label : kLabels)
        if (label.field == field)
            return label.key;
    return "";
}

std::span<const NoticeCode> FormFlow::reasons(TextField field)
{
    switch (field)
    {
    case TextField::source_url:
        return kPlaylistReasons;
    case TextField::xtream_server:
    case TextField::portal_url:
        return kAddressReasons;
    case TextField::tv_address:
        return kTvReasons;
    case TextField::xtream_user:
        return kUserReasons;
    case TextField::xtream_password:
    case TextField::tv_password:
        return kPasswordReasons;
    case TextField::portal_mac:
        return kMacReasons;
    case TextField::tv_user:
        return kSavedReasons;
    case TextField::http_header:
        return kHeaderReasons;
    case TextField::server_address:
        return kServerReasons;
    default:
        return {};
    }
}

FormFlow::~FormFlow()
{
    clear();
    for (auto &draft : drafts_)
        wipe(draft);
}

void FormFlow::wipe(Draft &draft)
{
    for (auto &value : draft.values)
        wipe_text(value);
}

TextField FormFlow::field(FormKind kind, unsigned step)
{
    const auto steps = steps_of(kind);
    return steps.fields[step < steps.count ? step : steps.count - 1];
}

bool FormFlow::form_field(TextField field)
{
    return field >= TextField::source_url;
}

bool FormFlow::password(TextField field)
{
    return field == TextField::xtream_password || field == TextField::tv_password;
}

void FormFlow::set_profile(std::string profile)
{
    if (profile == profile_)
        return;
    profile_ = std::move(profile);
    clear();
    for (auto &draft : drafts_)
        wipe(draft);
    drafts_.clear();
}

void FormFlow::drop(std::int64_t source)
{
    std::erase_if(drafts_,
                  [&](Draft &draft)
                  {
                      if (draft.source != source)
                          return false;
                      wipe(draft);
                      return true;
                  });
}

const FormFlow::Draft *FormFlow::draft(FormKind kind) const
{
    for (auto draft = drafts_.rbegin(); draft != drafts_.rend(); ++draft)
        if (draft->kind == kind)
            return &*draft;
    return nullptr;
}

const FormFlow::Draft *FormFlow::draft(FormKind kind, std::int64_t source,
                                       const std::string &target) const
{
    for (const auto &draft : drafts_)
        if (same_form(draft, kind, source, target))
            return &draft;
    return nullptr;
}

bool FormFlow::same(FormKind kind, std::int64_t source, const std::string &target) const
{
    return open_ && form_.kind == kind && form_.source == source && form_.target == target;
}

void FormFlow::start(FormKind kind, std::int64_t source, std::vector<std::string> values,
                     std::string target)
{
    clear();
    const unsigned count = steps_of(kind).count;
    const auto kept = std::ranges::find_if(drafts_, [&](const Draft &draft)
                                           { return same_form(draft, kind, source, target); });
    if (kept != drafts_.end() && kept->profile == profile_)
    {
        form_ = std::move(*kept);
        drafts_.erase(kept);
        error_ = std::exchange(form_.error, std::nullopt);
        touched_ = true;
        resuming_ = true;
        for (auto &value : values)
            wipe_text(value);
    }
    else
        form_ = {kind, source, std::move(target), 0, std::move(values), profile_, std::nullopt};
    for (unsigned step = count; step < form_.values.size(); ++step)
        wipe_text(form_.values[step]);
    form_.values.resize(count);
    for (unsigned step = 0; step < count; ++step)
        if (password(field(kind, step)))
            wipe_text(form_.values[step]);
    if (form_.step >= count)
        form_.step = 0;
    // A refused answer is offered again as it was typed.
    if (error_ && !password(field()) && field() != TextField::http_header)
        typed_.assign(form_.values[form_.step]);
    open_ = true;
}

void FormFlow::resume()
{
    resuming_ = false;
}

void FormFlow::fix(unsigned step)
{
    if (!open_ || step >= form_.step || password(field(form_.kind, step)))
        return;
    fixing_from_ = form_.step;
    form_.step = step;
    resuming_ = false;
    held_error_ = std::exchange(error_, std::nullopt);
    wipe_text(held_typed_);
    held_typed_.swap(typed_);
}

void FormFlow::unfix()
{
    if (!fixing())
        return;
    back_from_fix();
    resuming_ = true;
}

// To the step being fixed from, with its refusal.
void FormFlow::back_from_fix()
{
    form_.step = *std::exchange(fixing_from_, std::nullopt);
    wipe_text(typed_);
    typed_.swap(held_typed_);
    error_ = std::exchange(held_error_, std::nullopt);
}

const std::string &FormFlow::value(unsigned step) const
{
    return step < form_.values.size() ? form_.values[step] : kEmpty;
}

TextRequest FormFlow::request() const
{
    return request(form_.step);
}

TextRequest FormFlow::request(unsigned step) const
{
    const TextField at = field(form_.kind, step);
    const std::string initial = error_ && step == form_.step                   ? typed_
                                : password(at) || at == TextField::http_header ? kEmpty
                                                                               : value(step);
    TextRequest request;
    switch (at)
    {
    case TextField::source_url:
        request = text_request(TextField::source_url, "Playlist address",
                               "http(s)://host/playlist.m3u", initial, 0, kLiteralPlaceholder);
        break;
    case TextField::xtream_server:
        request = text_request(TextField::xtream_server, "Xtream server (1 of 3)",
                               "http(s)://provider.example:port", initial, 0, kLiteralPlaceholder);
        break;
    case TextField::xtream_user:
        request =
            text_request(TextField::xtream_user, "Xtream user name (2 of 3)", "User name", initial);
        break;
    case TextField::xtream_password:
        request = text_request(TextField::xtream_password, "Xtream password (3 of 3)", "Password");
        break;
    case TextField::portal_url:
        request = text_request(TextField::portal_url, "Portal address (1 of 2)",
                               "http(s)://provider.example/stalker_portal/c/", initial, 0,
                               kLiteralPlaceholder);
        break;
    case TextField::portal_mac:
        request = text_request(TextField::portal_mac, "Portal MAC code (2 of 2)",
                               "00:1A:79:12:34:56", initial, 17, kLiteralPlaceholder);
        break;
    case TextField::tv_address:
        if (form_.kind == FormKind::hdhomerun)
            request = text_request(TextField::tv_address, "HDHomeRun address",
                                   "http://192.168.1.10", initial, 0, kLiteralPlaceholder);
        else
            request = text_request(TextField::tv_address, "Tvheadend address (1 of 3)",
                                   "http://192.168.1.10:9981", initial, 0, kLiteralPlaceholder);
        break;
    case TextField::tv_user:
        request = text_request(TextField::tv_user, "Tvheadend user name (2 of 3)",
                               "Leave empty when this server needs no account", initial);
        break;
    case TextField::tv_password:
        request = text_request(TextField::tv_password, "Tvheadend password, optional (3 of 3)",
                               "Password");
        break;
    case TextField::http_user_agent:
        request = text_request(TextField::http_user_agent, "Source user agent (1 of 3)",
                               "Leave empty for the default", initial);
        break;
    case TextField::http_referrer:
        request = text_request(TextField::http_referrer, "Source referrer (2 of 3)",
                               "https://provider.example/", initial, 0, kLiteralPlaceholder);
        break;
    case TextField::http_header:
        request = text_request(TextField::http_header, "Custom HTTP header",
                               "Name: value; empty to save; - to clear all", initial);
        break;
    default:
        request = text_request(TextField::server_address, "Server address",
                               "http(s)://provider.example:port", initial, 0, kLiteralPlaceholder);
        break;
    }
    request.password = password(at);
    request.label_key = label(at);
    if (step == form_.step)
        request.problem = error_;
    if (request.max_chars != 0) // a longer refused text could never be offered
        request.initial = std::string(utf16_head(request.initial, request.max_chars));
    return request;
}

bool FormFlow::next(std::string value)
{
    if (!open_)
    {
        wipe_text(value);
        return false;
    }
    set(value);
    wipe_text(value);
    if (fixing_from_)
    {
        back_from_fix();
        resuming_ = true;
        return true;
    }
    if (form_.step + 1 >= form_.values.size())
        return false;
    ++form_.step;
    return true;
}

void FormFlow::set(std::string value)
{
    if (open_)
    {
        error_.reset();
        wipe_text(typed_);
        touched_ = true;
        auto &kept = form_.values[form_.step];
        wipe_text(kept);
        kept.assign(value);
    }
    wipe_text(value);
}

void FormFlow::refuse(std::string typed, NoticeCode why)
{
    if (open_)
    {
        wipe_text(typed_);
        if (!password(field()))
            typed_.assign(typed);
        error_ = why;
        touched_ = true;
    }
    wipe_text(typed);
}

void FormFlow::refuse_at(unsigned step, NoticeCode why)
{
    if (!open_ || step >= form_.values.size())
        return;
    fixing_from_.reset();
    held_error_.reset();
    wipe_text(held_typed_);
    resuming_ = false;
    for (unsigned at = step; at < form_.values.size(); ++at)
        if (password(field(form_.kind, at)))
            wipe_text(form_.values[at]);
    form_.step = step;
    wipe_text(typed_);
    if (!password(field()) && field() != TextField::http_header)
        typed_.assign(form_.values[step]);
    error_ = why;
    touched_ = true;
}

void FormFlow::leave()
{
    if (!open_)
        return;
    // A step being fixed is let go: the draft is where the form was, with its refusal.
    if (fixing_from_)
        back_from_fix();
    // A draft is something answered; a password is asked again.
    const bool answered = form_.step > 0 || touched_;
    const unsigned at = form_.step;
    for (unsigned step = 0; step < form_.values.size(); ++step)
        if (password(field(form_.kind, step)))
        {
            wipe_text(form_.values[step]);
            form_.step = std::min(form_.step, step);
        }
    if (answered)
    {
        // A refused header is not a value: the saved ones stay.
        if (form_.step == at && error_ && !password(field()) && field() != TextField::http_header)
        {
            wipe_text(form_.values[at]);
            form_.values[at].assign(typed_);
        }
        form_.error = form_.step == at ? error_ : std::nullopt;
        std::erase_if(drafts_,
                      [&](Draft &draft)
                      {
                          if (!same_form(draft, form_.kind, form_.source, form_.target))
                              return false;
                          wipe(draft);
                          return true;
                      });
        drafts_.push_back(std::move(form_));
        while (drafts_.size() > kDrafts)
        {
            wipe(drafts_.front());
            drafts_.erase(drafts_.begin());
        }
    }
    clear();
}

void FormFlow::clear()
{
    wipe(form_);
    form_ = {};
    wipe_text(typed_);
    error_.reset();
    wipe_text(held_typed_);
    held_error_.reset();
    touched_ = false;
    resuming_ = false;
    fixing_from_.reset();
    open_ = false;
}

} // namespace ptv
