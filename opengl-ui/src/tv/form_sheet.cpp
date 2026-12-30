// ProsperoTV - A source form resumed from its draft: what is kept, Type and Cancel.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/form_sheet.hpp"
#include "tv/draw.hpp"
#include "tv/i18n.hpp"
#include "tv/status_text.hpp"
#include "tv/stream_sniff.hpp"

#include <algorithm>

namespace ptv
{
namespace
{
constexpr Rect kPanel{460, 190, 1000, 700};
constexpr float kPad = 56;
constexpr float kRowHeight = 76;
constexpr float kButtonWidth = 240, kButtonHeight = 64, kButtonGap = 16;

bool address(TextField field)
{
    switch (field)
    {
    case TextField::source_url:
    case TextField::xtream_server:
    case TextField::portal_url:
    case TextField::tv_address:
    case TextField::http_referrer:
    case TextField::server_address:
        return true;
    default:
        return false;
    }
}

// A kept value as the sheet shows it: an address without its user or path, a header by its name.
std::string shown(TextField field, const std::string &value)
{
    if (value.empty())
        return "\xe2\x80\x94";
    if (field == TextField::http_header)
    {
        std::string names;
        for (std::size_t at = 0; at < value.size();)
        {
            const auto end = std::min(value.find('\n', at), value.size());
            const auto line = std::string_view(value).substr(at, end - at);
            const auto name = line.substr(0, line.find(':'));
            if (!name.empty())
                names += (names.empty() ? "" : ", ") + std::string(name);
            at = end + 1;
        }
        return names;
    }
    if (field == TextField::portal_mac && value.size() >= 5)
        return "\xe2\x80\xa2\xe2\x80\xa2:\xe2\x80\xa2\xe2\x80\xa2:\xe2\x80\xa2\xe2\x80\xa2:"
               "\xe2\x80\xa2\xe2\x80\xa2:" +
               value.substr(value.size() - 5);
    if (address(field) && !value.starts_with("/mnt/usb"))
    {
        if (value.find("://") != std::string::npos)
            return redact_address(value);
        return redact_address("x://" + value).substr(4); // refused for its missing scheme
    }
    return value;
}
} // namespace

void FormSheet::rebuild()
{
    const FormFlow &form = shared_.model.form();
    rows_.clear();
    for (unsigned step = 0; step < form.step(); ++step)
    {
        const TextField field = FormFlow::field(form.kind(), step);
        if (FormFlow::password(field))
            continue;
        rows_.push_back({step, tr(form.request(step).title_key), shown(field, form.value(step))});
    }
    title_ = tr(form.request().title_key);
    error_.clear();
    if (const auto why = form.error())
    {
        Notice notice;
        notice.level = Level::error;
        notice.code = *why;
        error_ = notice_text(notice).title;
        // What was refused beside why; a header is not shown, it may hold a secret.
        const TextField at = FormFlow::field(form.kind(), form.step());
        if (const auto &refused = form.refused(); !refused.empty() && at != TextField::http_header)
            error_ += " \xc2\xb7 " + shown(at, refused);
    }
    // The refusal is the step's field message (3i1), set by the App from the form; the field
    // holds what was refused as the sheet shows it.
    const auto message = shared_.messages.field(FieldId::form_step);
    const TextField at = FormFlow::field(form.kind(), form.step());
    const auto &refused = form.refused();
    field_ = {"", refused.empty() || at == TextField::http_header ? std::string() : shown(at, refused),
              message};
}

void FormSheet::sync(bool keyboard, ui::Feedback &feedback)
{
    const bool wanted = shared_.model.form().resuming() && !keyboard;
    if (wanted == open_)
        return;
    open_ = wanted;
    if (!open_)
        return;
    rebuild();
    focus_ = type_button();
    feedback.play(audio::Cue::open);
}

void FormSheet::handle(const InputFrame &input, ui::Feedback &feedback)
{
    if (!open_)
        return;
    auto &model = shared_.model;
    const int type = type_button(), cancel = type + 1;
    if (input.is_pressed(Action::back))
    {
        feedback.play(audio::Cue::back);
        open_ = false;
        model.leave_form();
        return;
    }
    if (input.nav != Direction::none)
    {
        int next = focus_;
        if (input.nav == Direction::up)
            next = focus_ >= type ? type - 1 : focus_ - 1;
        else if (input.nav == Direction::down)
            next = focus_ < type ? focus_ + 1 : focus_;
        else if (focus_ >= type)
            next = input.nav == Direction::right ? cancel : type; // mirrored with the screen
        next = std::clamp(next, 0, cancel);
        if (next != focus_)
        {
            focus_ = next;
            feedback.play(audio::Cue::focus);
        }
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error);
        return;
    }
    if (!input.is_pressed(Action::confirm))
        return;
    feedback.play(audio::Cue::select);
    open_ = false;
    if (focus_ == cancel)
        model.cancel_form();
    else if (focus_ == type)
        model.type_form();
    else
        model.fix_form(rows_[static_cast<std::size_t>(focus_)].step);
}

void FormSheet::draw(ui::Canvas &canvas) const
{
    if (!open_)
        return;
    auto &list = canvas.list;
    const auto &fonts = canvas.fonts;
    const auto &theme = shared_.theme;
    ui::Painter paint(list, fonts, theme, canvas.glass);
    list.rounded_rect({0, 0, kWidth, kHeight}, 0, Color{0, 0, 0, 0.7f});
    const float left = kPanel.x + kPad, width = kPanel.w - 2 * kPad;
    const float x = left; // a right-to-left language mirrors the whole screen
    // As tall as what it holds, centred.
    const float rows = static_cast<float>(rows_.size()) * kRowHeight;
    const float field = !field_.message ? 0 : widgets::field_height(field_) - widgets::kFieldLabel;
    const float height =
        kPad + 56 + field + (rows_.empty() ? 0 : 24 + rows) + 40 + kButtonHeight + kPad;
    const Rect panel{kPanel.x, (kHeight - height) / 2, kPanel.w, height};
    draw_glass(canvas, theme, panel, 24);
    float y = panel.y + kPad + 30;
    ui::text(list, fonts.semibold, fonts.semibold.font->fit(title_, 34, width), x, y, 34,
             theme.text);
    y += 26;
    // Refused: the step's field under its title, with the reason.
    if (field_.message)
    {
        widgets::draw_field(list, fonts, x, y - widgets::kFieldLabel + 8, width, field_);
        y += field;
    }
    if (!rows_.empty())
    {
        y += 24;
        for (std::size_t i = 0; i < rows_.size(); ++i)
        {
            const Rect row{left - 16, y, width + 32, kRowHeight - 8};
            if (focus_ == static_cast<int>(i))
                draw_focus(list, row, 12, FocusKind::stacked, shared_.focus_pop.value());
            ui::text(list, fonts.regular, fonts.regular.font->fit(rows_[i].label, 19, width), x,
                     y + 26, 19, theme.text_muted);
            ui::text(list, fonts.regular, fonts.regular.font->fit(rows_[i].value, 25, width), x,
                     y + 56, 25, theme.text);
            y += kRowHeight;
        }
    }
    // Type, the main way on, looks like one only with the focus.
    const float top = panel.y + panel.h - kPad - kButtonHeight;
    const int type = type_button();
    for (int i = 0; i < 2; ++i)
    {
        const float step = static_cast<float>(i) * (kButtonWidth + kButtonGap);
        const Rect r{left + step, top, kButtonWidth, kButtonHeight};
        const bool focused = focus_ == type + i;
        if (focused)
            draw_focus(list, r, paint.control_radius(r), FocusKind::small,
                       shared_.focus_pop.value());
        ui::Look look;
        look.focus = focused ? 1.0f : 0.0f;
        paint.button(r, tr(i == 0 ? "Type" : "Cancel"),
                     i == 0 && focused ? ui::ButtonKind::primary : ui::ButtonKind::secondary, look);
    }
    const ui::Hint hints[] = {{ui::Button::cross, tr(focus_ < type    ? "Change"
                                                     : focus_ == type ? "Type"
                                                                      : "Cancel")},
                              {ui::Button::circle, tr("Back")}};
    ui::HintLayout layout;
    layout.size = 32.0f;
    layout.text_size = 22.0f;
    layout.item_gap = 34.0f;
    layout.cy = 1000.0f;
    draw_hint_row(list, fonts, hints, 2, kPanel.x, kPanel.w, layout);
}

} // namespace ptv
