// ProsperoTV - Channel and time grid.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include "tv/guide_sheet.hpp"
#include "tv/draw.hpp"
#include "tv/locale_format.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/platform.hpp"
#include "tv/persisted_text.hpp"
#include <algorithm>

namespace ptv
{
namespace
{
constexpr unsigned kRows = 7;
constexpr std::int64_t kWindow = 2 * 3600;
constexpr float kTimeX = 435, kTimeWidth = 1360, kRowY = 304, kRowHeight = 70;
} // namespace
void GuideSheet::open(std::string_view channel, ui::Feedback &feedback, std::int64_t time)
{
    open_ = true;
    page_.open();
    menu_.dismiss();
    actions_ = jobs_ = false;
    channel_ = channel;
    row_ = static_cast<unsigned>(std::max(0, shared_.model.position_of(channel)));
    top_ = row_;
    time_ = time ? time : static_cast<std::int64_t>(platform::unix_time());
    left_ = time_ / 1800 * 1800;
    revision_ = shared_.model.revision();
    keep_in_view();
    feedback.play(audio::Cue::open);
}
void GuideSheet::keep_in_view()
{
    const auto &model = shared_.model;
    row_ = std::min(row_, model.visible_count() ? model.visible_count() - 1 : 0);
    if (row_ < top_)
        top_ = row_;
    if (row_ >= top_ + kRows)
        top_ = row_ - kRows + 1;
    if (time_ < left_ || time_ >= left_ + kWindow)
        left_ = time_ / 1800 * 1800;
    if (model.visible_count())
        channel_ = model.channel(model.visible(row_)).id;
}
void GuideSheet::update(float dt)
{
    const bool reduce = shared_.settings.reduced_motion;
    page_.update(dt, reduce);
    menu_.update(dt, reduce);
    if (!open_)
        return;
    if (revision_ != shared_.model.revision())
    {
        row_ = static_cast<unsigned>(std::max(0, shared_.model.position_of(channel_)));
        revision_ = shared_.model.revision();
    }
    keep_in_view();
    if (jobs_)
        sync_menu(false);
}

void GuideSheet::sync_menu(bool level, int focus)
{
    std::vector<widgets::MenuItem> items;
    std::string seen;
    if (jobs_)
    {
        const char *states[] = {tr("Pending"), tr("Recording"), tr("Done"), tr("Failed"),
                                tr("Canceled")};
        std::vector<std::int64_t> ids;
        for (const auto &job : shared_.model.programme_jobs())
        {
            seen += std::to_string(job.id) + ':' + std::to_string(job.state) + ';';
            widgets::MenuItem item;
            // The programme first, its state at the end where a long title can't hide it; what
            // it is and when under them.
            item.label = locale::isolate(job.title);
            item.value = states[std::clamp(job.state, 0, 4)];
            item.detail = std::string(job.recording ? tr("Record") : tr("Remind")) + " · " +
                          locale::isolate(locale::date_time(job.start));
            if (const auto result = job_result_text(job.state, job.result); !result.empty())
                item.detail += " · " + result;
            provider_text(shared_.fonts, item); // the programme's title
            item.stay = true; // Cross removes or stops it; the list stays
            item.id = static_cast<int>(ids.size()); // an index: a job's id is 64 bits
            ids.push_back(job.id);
            items.push_back(std::move(item));
        }
        if (!level && seen == jobs_seen_)
            return;
        jobs_seen_ = seen;
        job_ids_ = std::move(ids);
    }
    else
    {
        // The first two say what Cross does to this programme: set it, or take it back.
        bool recording = false, reminder = false;
        const auto &model = shared_.model;
        if (const auto *p = selected())
        {
            const std::string channel(model.channel(model.visible(row_)).id);
            const auto same = [&](const ProgrammeJob &job)
            {
                return job.source == model.selected_source_id() && job.channel == channel &&
                       job.start == p->start;
            };
            for (const auto &job : model.programme_jobs())
                if (same(job) && job.state < 2)
                    (job.recording ? recording : reminder) = true;
            for (const auto &job : model.waiting_recordings()) // the drive scan not done yet
                recording = recording || same(job);
        }
        const char *actions[] = {recording ? tr("Cancel recording") : tr("Record to USB"),
                                 reminder ? tr("Cancel reminder") : tr("Set reminder"),
                                 tr("Scheduled programs"), tr("Update guide"),
                                 tr("Match XMLTV channel")};
        for (int i = 0; i < 5; ++i)
        {
            widgets::MenuItem item;
            item.label = actions[i];
            item.stay = i == 2; // a level of its own
            item.more = i == 2;
            item.disabled = i < 2 && selected() == nullptr;
            item.id = i;
            items.push_back(std::move(item));
        }
    }
    if (!level)
    {
        menu_.set_items(std::move(items));
        return;
    }
    const auto *p = selected();
    std::string title = jobs_ ? tr("Scheduled programs") : tr("Program actions");
    std::string subtitle = jobs_   ? tr("Keep ProsperoTV running for recordings and reminders.")
                           : p     ? p->title
                                   : std::string();
    if (menu_.is_open())
        menu_.show(std::move(title), std::move(subtitle), std::move(items), focus);
    else
        menu_.open(std::move(title), std::move(subtitle), std::move(items), focus);
}

const Programme *GuideSheet::selected() const
{
    const auto &model = shared_.model;
    if (row_ >= model.visible_count())
        return nullptr;
    return model.guide().now(model.channel(model.visible(row_)).id, time_);
}
void GuideSheet::handle(const InputFrame &input, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    page_.handle(input);
    if (actions_ || jobs_)
    {
        // Back from Scheduled programs is the actions again, on its own row.
        if (jobs_ && input.is_pressed(Action::back))
        {
            jobs_ = false;
            actions_ = true;
            sync_menu(true, 2);
            feedback.play(audio::Cue::back);
            return;
        }
        const auto jobs = model.programme_jobs();
        const widgets::SheetEvent event = menu_.handle(input, feedback);
        if (event == widgets::SheetEvent::closed)
        {
            actions_ = jobs_ = false;
            return;
        }
        if (event != widgets::SheetEvent::chosen)
            return;
        const int chosen = menu_.chosen();
        if (jobs_)
        {
            if (const auto *item = menu_.focused();
                item && item->id >= 0 && static_cast<std::size_t>(item->id) < job_ids_.size())
                model.cancel_programme_job(job_ids_[static_cast<std::size_t>(item->id)]);
            sync_menu(false);
            return;
        }
        if (chosen == 2)
        {
            actions_ = false;
            jobs_ = true;
            sync_menu(true, 0);
            return;
        }
        actions_ = false; // the sheet closed itself
        if (chosen == 4 && row_ < model.visible_count())
            model.edit_guide_mapping(model.visible(row_));
        else if (chosen == 3)
            model.refresh_guide();
        else if (const auto *p = selected())
            model.schedule_programme(model.visible(row_), *p, chosen == 0);
        return;
    }
    if (input.is_pressed(Action::back) || input.is_pressed(Action::r3))
    {
        dismiss();
        feedback.play(audio::Cue::back);
        return;
    }
    if (input.is_pressed(Action::menu))
    {
        actions_ = true;
        sync_menu(true, 0);
        feedback.play(audio::Cue::open);
        return;
    }
    if (input.is_pressed(Action::north))
    {
        model.ask_query();
        return;
    }
    if (input.is_pressed(Action::west))
    {
        time_ = static_cast<std::int64_t>(platform::unix_time());
        keep_in_view();
        return;
    }
    if (input.is_pressed(Action::confirm) && row_ < model.visible_count())
    {
        const auto *p = selected();
        const bool playing =
            p ? model.play_programme(model.visible(row_), *p) : model.play(model.visible(row_));
        if (playing)
            dismiss();
        else
            feedback.play(audio::Cue::error);
        return;
    }
    const auto previous = time_;
    const auto row = row_;
    if (input.nav == Direction::up && row_)
        --row_;
    if (input.nav == Direction::down && row_ + 1 < model.visible_count())
        ++row_;
    if (input.is_pressed(Action::jump_prev))
        row_ = row_ > kRows ? row_ - kRows : 0;
    if (input.is_pressed(Action::jump_next))
        row_ += kRows;
    if (input.is_pressed(Action::page_prev))
        time_ -= 86400;
    if (input.is_pressed(Action::page_next))
        time_ += 86400;
    if (input.nav == Direction::left || input.nav == Direction::right)
    {
        const auto *p = selected();
        time_ = p ? input.nav == Direction::left ? p->start - 1 : p->end
                  : time_ + (input.nav == Direction::left ? -1800 : 1800);
    }
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    time_ = std::clamp(time_, now - 14 * 86400, now + 14 * 86400);
    keep_in_view();
    if (previous != time_ || row != row_)
        feedback.play(audio::Cue::focus);
}
void GuideSheet::draw(ui::Canvas &canvas) const
{
    if (!open_)
        return;
    const auto &model = shared_.model;
    auto &list = canvas.list;
    const auto &fonts = canvas.fonts;
    const auto &theme = shared_.theme;
    // A whole page over the screen: the layer frame, flat and edge to edge.
    widgets::PanelLook look;
    look.scrim = 0.0f;
    look.glass = false;
    look.fill = tone::night.with_alpha(0.98f);
    look.radius = 0.0f;
    page_.begin(canvas, theme, {0, 0, kWidth, kHeight}, look);
    ui::text(list, fonts.display, tr("Program guide"), kMargin, 155, 48, theme.text);
    ui::text(list, fonts.semibold, locale::date_time(time_), kWidth - kMargin, 155, 27,
             tone::accent_text, gfx::Align::right);
    ui::text(list, fonts.regular, model.guide_status(), kMargin, 205, 22, theme.text_muted);
    if (!model.query().empty())
        ui::text(list, fonts.regular,
                 locale::fill(tr("Search: %s (channels or programs on now)"), {model.query()}),
                 kMargin, 245, 22, tone::accent_text);
    for (int tick = 0; tick <= 4; ++tick)
    {
        const float x = kTimeX + kTimeWidth * static_cast<float>(tick) / 4;
        ui::text(list, fonts.mono, locale::time_of_day(left_ + tick * 1800), x, 283, 20,
                 theme.text_muted, tick == 4 ? gfx::Align::right : gfx::Align::left);
    }
    for (unsigned row = top_; row < model.visible_count() && row < top_ + kRows; ++row)
    {
        const auto channel = model.channel(model.visible(row));
        const float y = kRowY + static_cast<float>(row - top_) * kRowHeight;
        const bool focus = row == row_;
        list.rounded_rect({kMargin, y, kTimeX - kMargin - 10, kRowHeight - 5}, 9,
                          kWhite.with_alpha(focus ? 0.16f : 0.04f));
        const auto name = shown_name(fonts, channel);
        const auto &face = face_for(fonts, fonts.semibold, name);
        ui::text(list, face, face.font->fit(name, 22, kTimeX - kMargin - 40), kMargin + 15, y + 40,
                 22, theme.text);
        list.rounded_rect({kTimeX, y, kTimeWidth, kRowHeight - 5}, 8, kWhite.with_alpha(0.025f));
        const auto programmes = model.guide().programmes(channel.id);
        bool any = false, ringed = false;
        for (const auto &p : programmes)
        {
            const auto end = p.end > p.start ? p.end : p.start + 1800;
            if (end <= left_)
                continue;
            if (p.start >= left_ + kWindow)
                break;
            any = true;
            const float x = kTimeX + kTimeWidth *
                                         static_cast<float>(std::max(p.start, left_) - left_) /
                                         static_cast<float>(kWindow);
            const float right =
                kTimeX + kTimeWidth * static_cast<float>(std::min(end, left_ + kWindow) - left_) /
                             static_cast<float>(kWindow);
            const Rect cell{x + 1, y, std::max(1.0f, right - x - 3), kRowHeight - 5};
            const bool active = focus && p.start <= time_ && time_ < end;
            if (active && !actions_ && !jobs_ && shared_.sheet_focused)
            {
                draw_focus(list, cell, 8, FocusKind::small, shared_.focus_pop.value());
                ringed = true;
            }
            list.rounded_rect(cell, 8, kWhite.with_alpha(active ? 0.2f : 0.08f));
            if (cell.w > 32)
            {
                const auto &title = face_for(fonts, fonts.regular, p.title);
                ui::text(list, title, title.font->fit(p.title, 21, cell.w - 22), x + 12, y + 39, 21,
                         theme.text);
            }
        }
        // Nothing on at the focused time: the ring goes round the row's strip.
        if (focus && !ringed && !actions_ && !jobs_ && shared_.sheet_focused)
            draw_focus(list, {kTimeX, y, kTimeWidth, kRowHeight - 5}, 8, FocusKind::small,
                       shared_.focus_pop.value());
        if (!any)
            ui::text(list, fonts.regular, tr("No program information"), kTimeX + 14, y + 40, 21,
                     theme.text_muted);
    }
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    if (now >= left_ && now < left_ + kWindow)
    {
        const float x =
            kTimeX + kTimeWidth * static_cast<float>(now - left_) / static_cast<float>(kWindow);
        list.rounded_rect({x, kRowY - 7, 2, kRows * kRowHeight}, 0, tone::accent);
    }
    if (const auto *p = selected())
    {
        const auto &face = face_for(fonts, fonts.semibold, p->title);
        ui::text(list, face, face.font->fit(p->title, 29, 1450), kMargin, 855, 29, theme.text);
        const auto channel = model.channel(model.visible(row_));
        const auto available = !model.programme_url(channel, *p, now).empty();
        const std::string status =
            locale::isolate(locale::time_of_day(p->start) + " - " + locale::time_of_day(p->end)) +
            " · " +
            (available                         ? tr("Catch-up available")
             : p->start <= now && now < p->end ? tr("On now")
             : p->start > now                  ? tr("Upcoming")
                                               : tr("Archive unavailable"));
        ui::text(list, fonts.regular, status, kMargin, 890, 22,
                 available ? tone::accent_text : theme.text_muted);
        const auto &body = face_for(fonts, fonts.regular, p->description);
        ui::text(list, body, body.font->fit(p->description, 21, kWidth - 2 * kMargin), kMargin, 926,
                 21, theme.text_muted);
    }
    else if (model.visible_count() == 0)
        ui::text(list, fonts.regular,
                 tr("No channels match the current category, folder or search."), kMargin, 400, 26,
                 theme.text_muted);
    widgets::Panel::end(list);
    menu_.draw(list, fonts, shared_.focus_pop.value(), shared_.sheet_focused);
}
void GuideSheet::hints(widgets::HintBar &bar) const
{
    if (!is_open())
        return;
    if (actions_ || jobs_)
    {
        if (menu_.focus() >= 0)
            bar.add(ui::Button::cross, jobs_ ? tr("Remove or stop the selected recording or reminder") : tr("Choose"));
        bar.add(ui::Button::circle, tr("Back"));
        return;
    }
    bar.add(ui::Button::cross, tr("Watch"));
    bar.add(ui::Button::l1, tr("Day"), ui::Button::r1);
    bar.add(ui::Button::l2, tr("Page"), ui::Button::r2);
    bar.add(ui::Button::triangle, tr("Search"));
    bar.add(ui::Button::options, tr("Options"));
    bar.add(ui::Button::circle, tr("Back")); // six at most: Now (Square) gives way
}
} // namespace ptv
