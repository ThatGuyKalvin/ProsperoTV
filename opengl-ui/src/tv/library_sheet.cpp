// ProsperoTV - Provider categories and favorite folders.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/library_sheet.hpp"
#include "tv/draw.hpp"
#include "tv/locale_format.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"
#include "tv/category_path.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace ptv
{
LibrarySheet::LibrarySheet(Shared &shared, TextInput &text) : shared_(shared), text_(text)
{
    sheet_.set_fonts(shared.fonts);
}

void LibrarySheet::sync(bool level, int focus)
{
    auto &model = shared_.model;
    values_.clear();
    branches_.clear();
    std::vector<widgets::MenuItem> rows;
    std::string title, subtitle;
    if (number_pad_)
    {
        title = tr("Channel number");
        subtitle = tr("Watch a channel in the current list");
    }
    else if (channel_options_)
    {
        if (hidden_list_)
        {
            title = tr("Hidden channels");
            for (const auto at : model.hidden_channels())
            {
                const auto channel = model.channel(at);
                values_.emplace_back(channel.id);
                widgets::MenuItem row;
                row.label = label_text(channel.name);
                provider_text(shared_.fonts, row);
                row.value = tr("Hidden");
                row.stay = true;
                row.id = static_cast<int>(rows.size());
                rows.push_back(std::move(row));
            }
            if (rows.empty())
            {
                widgets::MenuItem none;
                none.label = tr("No hidden channels");
                none.disabled = true;
                rows.push_back(std::move(none));
            }
        }
        else
        {
            title = tr("Channel options");
            if (const auto channel = model.find(channel_);
                channel && model.content_allowed(*channel))
                subtitle = shown_name(shared_.fonts, *channel);
            for (const char *label :
                 {tr("Rename channel"), tr("Use provider name"), tr("Hide channel"), tr("Move up"),
                  tr("Move down"), tr("Reset list order"), tr("Hidden channels")})
            {
                widgets::MenuItem row;
                row.label = label;
                const auto action = rows.size();
                const bool ranked =
                    model.group() == Group::recently_added || model.group() == Group::most_watched;
                row.disabled =
                    (channel_.empty() && action < 5) || (ranked && action >= 3 && action <= 5);
                // Each stays: the keyboard comes over it, and Back from there returns here.
                row.stay = true;
                row.more = action == 6;
                row.id = static_cast<int>(action);
                rows.push_back(std::move(row));
            }
        }
    }
    else
    {
        title = folders_ ? tr("Favorite folders") : tr("Provider categories");
        widgets::MenuItem all;
        all.label = folders_ ? tr("All favorites") : tr("All provider categories");
        if (!folders_ && !category_path_.empty())
        {
            all.label = locale::fill(tr("Browse all in %s"), {label_text(category_path_)});
            all.value = model.category_hidden(category_path_) ? tr("Hidden") : "";
        }
        all.stay = true; // the sheet decides whether it closes
        all.checked = folders_ ? model.folder().empty()
                               : model.provider_category() == category_path_;
        rows.push_back(std::move(all));
        if (folders_)
        {
            values_ = model.folders();
            for (const auto &folder : values_)
            {
                widgets::MenuItem row;
                row.label = folder;
                row.value = !channel_.empty() && model.in_folder(folder, channel_)
                                ? tr("Channel included")
                                : "";
                row.checked = model.folder() == folder;
                row.stay = true;
                row.id = static_cast<int>(rows.size());
                rows.push_back(std::move(row));
            }
        }
        else
        {
            std::map<std::string, std::pair<unsigned, bool>> children;
            for (const auto &category : model.provider_categories())
            {
                std::string_view child = category.value;
                bool branch = false;
                while (category_parent(child) != category_path_ && !child.empty())
                {
                    child = category_parent(child);
                    branch = true;
                }
                if (child.empty())
                    continue;
                auto &row = children[std::string(child)];
                row.first += category.count;
                row.second = row.second || branch;
            }
            for (const auto &[child, info] : children)
            {
                values_.push_back(child);
                branches_.push_back(info.second);
                widgets::MenuItem row;
                row.label = label_text(category_leaf(child));
                provider_text(shared_.fonts, row);
                row.value = model.category_rule(child) == 1   ? tr("PIN required")
                            : model.category_rule(child) == 2 ? tr("Approved for kids")
                            : model.category_hidden(child)    ? tr("Hidden")
                            : info.second                     ? tr("Subcategories")
                                                              : locale::number(info.first);
                row.more = info.second;
                row.checked = !info.second && model.provider_category() == child;
                row.stay = true;
                row.id = static_cast<int>(rows.size());
                rows.push_back(std::move(row));
            }
        }
    }
    if (level)
        sheet_.show(std::move(title), std::move(subtitle), std::move(rows), focus);
    else
    {
        sheet_.set_subtitle(std::move(subtitle));
        sheet_.set_items(std::move(rows));
    }
    seen_revision_ = model.revision();
    dirty_ = false;
}

void LibrarySheet::open(bool folders, std::string channel, ui::Feedback &feedback, bool allow_play)
{
    folders_ = folders;
    channel_options_ = false;
    hidden_list_ = false;
    editing_source_ = shared_.model.selected_source_id();
    allow_play_ = allow_play;
    number_pad_ = false;
    number_.clear();
    number_key_ = 0;
    category_path_.clear();
    channel_ = std::move(channel);
    sync(true, 0);
    sheet_.open(sheet_.title(), sheet_.subtitle(), sheet_.items(), 0);
    feedback.play(audio::Cue::open);
}

void LibrarySheet::dismiss()
{
    if (sheet_.is_open())
        text_.cancel(std::exchange(asked_, 0));
    sheet_.close();
}

void LibrarySheet::named(const std::string *text)
{
    asked_ = 0;
    if (text == nullptr || text->empty())
        return;
    if (!shared_.model.create_folder(*text))
        shared_.messages.block(tr("Folder could not be created"),
                                tr("Use a new name. Check that storage is available."));
    dirty_ = true;
}

void LibrarySheet::handle(const InputFrame &input, ui::Feedback &feedback)
{
    if (channel_options_)
    {
        handle_channel_options(input, feedback);
        return;
    }
    if (number_pad_)
    {
        handle_number_pad(input, feedback);
        return;
    }
    if (allow_play_ && !folders_ && input.is_pressed(Action::page_next))
    {
        number_pad_ = true;
        number_.clear();
        number_key_ = 0;
        sync(true, -1);
        feedback.play(audio::Cue::open);
        return;
    }
    if (input.is_pressed(Action::page_prev))
    {
        opener_row_ = sheet_.focus();
        channel_options_ = true;
        sync(true, channel_.empty() ? 6 : 0);
        feedback.play(audio::Cue::open);
        return;
    }
    if (input.is_pressed(Action::back) || input.is_pressed(Action::touch))
    {
        if (!folders_ && !category_path_.empty() && input.is_pressed(Action::back))
        {
            // Up one level, on the category it came from.
            const std::string left = category_path_;
            category_path_ = category_parent(category_path_);
            sync(true, 0);
            const auto found = std::find(values_.begin(), values_.end(), left);
            if (found != values_.end())
                sheet_.set_focus(static_cast<int>(found - values_.begin()) + 1);
            feedback.play(audio::Cue::back);
            return;
        }
        dismiss();
        feedback.play(audio::Cue::back);
        return;
    }
    auto &model = shared_.model;
    if (dirty_ || seen_revision_ != model.revision())
        sync();
    if (folders_ && input.is_pressed(Action::north))
    {
        if (text_.ready())
            asked_ = text_.ask(
                text_request(TextField::folder_name, "New favorite folder", "Folder name", {}, 32),
                [this](const std::string *text) { named(text); });
        return;
    }
    // Options closes the sheet, as on every sheet.
    const auto event = sheet_.handle(input, feedback);
    if (event == widgets::SheetEvent::closed)
    {
        dismiss();
        return;
    }
    const int at = sheet_.focus();
    const std::string value = at > 0 && static_cast<std::size_t>(at) <= values_.size()
                                  ? values_[static_cast<std::size_t>(at - 1)]
                                  : (folders_ ? std::string() : category_path_);
    if (folders_ && input.is_pressed(Action::west) && !value.empty())
    {
        // Asked first, Cancel where the focus opens; the answer comes to remove_folder().
        widgets::DialogView ask = widgets::decision(
            locale::fill(tr("Delete %s?"), {label_text(value)}),
            tr("The channels in it stay favorites."),
            {tr("Delete"), widgets::Verb::remove_folder, true});
        ask.folder = value;
        shared_.messages.block(std::move(ask));
        return;
    }
    if (!folders_ && input.is_pressed(Action::north) && !value.empty())
    {
        if (!model.parental().enabled())
            shared_.messages.block(tr("Set a parent PIN in Settings first"),
                                   tr("Locking a category needs a parent PIN."));
        else if (!model.set_category_rule(value, (model.category_rule(value, false) + 1) % 3))
            feedback.play(audio::Cue::error);
        sync();
        return;
    }
    if ((folders_ ? input.is_pressed(Action::page_next) && !channel_.empty()
                  : input.is_pressed(Action::west)) &&
        !value.empty())
    {
        bool saved = false;
        if (folders_)
        {
            for (unsigned i = 0; i < model.channel_count(); ++i)
                if (model.channel(i).id == channel_)
                {
                    saved = model.put_in_folder(value, i, !model.in_folder(value, channel_));
                    break;
                }
        }
        else
        {
            if (model.category_hidden(category_parent(value)))
            {
                shared_.messages.block(
                    tr("Show the parent category first"),
                    locale::fill(tr("%s is hidden. Show it, then this category."),
                                 {locale::isolate(std::string(category_parent(value)))}));
                return;
            }
            saved = model.hide_category(value, !model.category_hidden(value));
        }
        if (!saved)
            shared_.messages.block(tr("The change could not be saved"),
                                   tr("The console's storage refused the change."));
        sync();
    }
    else if (event == widgets::SheetEvent::chosen)
    {
        if (!folders_ && at > 0 && branches_[static_cast<std::size_t>(at - 1)])
        {
            category_path_ = value;
            sync(true, 0);
            return;
        }
        if (folders_)
            model.set_folder(value);
        else if (!model.category_hidden(value))
            model.set_provider_category(value);
        else
        {
            feedback.play(audio::Cue::error);
            return;
        }
        dismiss();
    }
}

void LibrarySheet::remove_folder(const std::string &folder, ui::Feedback &feedback)
{
    // The folder goes; the channels in it stay favorites.
    if (shared_.model.remove_folder(folder))
    {
        shared_.messages.confirm(ToastCode::folder_deleted, folder);
        feedback.play(audio::Cue::back);
    }
    else
        feedback.play(audio::Cue::error);
    if (sheet_.is_open() && folders_ && !channel_options_)
        sync(true, 0);
}

void LibrarySheet::renamed_channel(const std::string *text)
{
    asked_ = 0;
    if (!text || !sheet_.is_open())
        return;
    auto &model = shared_.model;
    if (model.selected_source_id() != editing_source_ || !model.rename_channel(channel_, *text))
        shared_.messages.block(tr("The change could not be saved"),
                                   tr("The console's storage refused the change."));
    dirty_ = true;
}

void LibrarySheet::handle_channel_options(const InputFrame &input, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    if (input.is_pressed(Action::back) || input.is_pressed(Action::touch))
    {
        // One level: the hidden channels go back to the options, these to the list.
        if (hidden_list_)
            hidden_list_ = false;
        else
            channel_options_ = false;
        // Back on the row that opened this level.
        sync(true, channel_options_ ? 6 : std::max(0, opener_row_));
        feedback.play(audio::Cue::back);
        return;
    }
    if (dirty_ || seen_revision_ != model.revision())
        sync();
    // Options closes the whole sheet, as on every sheet.
    const auto event = sheet_.handle(input, feedback);
    if (event == widgets::SheetEvent::closed)
    {
        dismiss();
        return;
    }
    if (event != widgets::SheetEvent::chosen)
        return;
    const auto at = static_cast<unsigned>(sheet_.focus());
    bool saved = false;
    if (model.selected_source_id() != editing_source_)
    {
        dismiss();
        return;
    }
    if (hidden_list_)
    {
        if (at >= values_.size())
            return;
        saved = model.hide_channel(values_[at], false);
    }
    else if (at == 6)
    {
        hidden_list_ = true;
        sync(true, 0);
        return;
    }
    else if (at == 0)
    {
        const auto channel = model.find(channel_);
        if (channel && text_.ready())
            asked_ = text_.ask(text_request(TextField::channel_name, "Rename channel",
                                            "Channel name", std::string(channel->name), 64),
                               [this](const std::string *text) { renamed_channel(text); });
        return;
    }
    else if (at == 1)
        saved = model.rename_channel(channel_, "");
    else if (at == 2)
        saved = model.hide_channel(channel_, true);
    else if (at == 3 || at == 4)
        saved = model.move_channel(channel_, at == 3 ? -1 : 1);
    else if (at == 5)
        saved = model.reset_channel_order();
    if (!saved)
        shared_.messages.block(tr("The change could not be saved"),
                                   tr("The console's storage refused the change."));
    else
        feedback.play(audio::Cue::select);
    sync();
}

void LibrarySheet::handle_number_pad(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::back) || input.is_pressed(Action::touch))
    {
        number_pad_ = false;
        sync(true, 0);
        feedback.play(audio::Cue::back);
        return;
    }
    if (input.is_pressed(Action::menu))
    {
        dismiss();
        feedback.play(audio::Cue::back);
        return;
    }
    // The pad keeps 1-2-3 left to right in every language: the app's mirrored left and right
    // are turned back here.
    Direction nav = input.nav;
    if (interface_rtl() && (nav == Direction::left || nav == Direction::right))
        nav = nav == Direction::left ? Direction::right : Direction::left;
    const int key = number_key_;
    if (nav == Direction::left && number_key_ % 3 > 0)
        --number_key_;
    if (nav == Direction::right && number_key_ % 3 < 2)
        ++number_key_;
    if (nav == Direction::up && number_key_ >= 3)
        number_key_ -= 3;
    if (nav == Direction::down && number_key_ < 12)
        number_key_ += 3;
    if (key != number_key_)
        feedback.play(audio::Cue::focus);
    if (input.is_pressed(Action::west))
    {
        if (!number_.empty())
            number_.pop_back();
    }
    if (!input.is_pressed(Action::confirm))
        return;
    if (number_key_ == 12)
        number_.clear();
    else if (number_key_ == 14)
    {
        number_pad_ = false;
        sync(true, 0);
    }
    else if (number_key_ == 13)
    {
        auto &model = shared_.model;
        const int position = model.position_for_number(number_);
        if (position < 0)
        {
            shared_.messages.block(position == -2 ? tr("Several channels use this number")
                                                   : tr("No channel with this number"),
                                    tr("Choose a narrower list if numbers repeat."));
            feedback.play(audio::Cue::error);
        }
        else if (model.play(model.visible(static_cast<unsigned>(position))))
            dismiss();
    }
    else if (number_key_ == 11)
    {
        if (!number_.empty())
            number_.pop_back();
    }
    else if (number_.size() < 16)
    {
        const char digit = number_key_ < 9    ? static_cast<char>('1' + number_key_)
                           : number_key_ == 9 ? '.'
                                              : '0';
        if (digit != '.' || (!number_.empty() && number_.find('.') == std::string::npos))
            number_ += digit;
    }
}

void LibrarySheet::draw_number_pad(gfx::DrawList &draw, const ui::Fonts &fonts,
                                   const Rect &body) const
{
    constexpr float kKeyH = 80.0f, kGap = 16.0f;
    const float kKeyW = std::min(176.0f, (body.w - 2.0f * kGap) / 3.0f);
    ui::text(draw, fonts.mono, number_.empty() ? "_" : number_, body.x, body.y + 56.0f, 48.0f,
             tone::cream);
    const char *keys[] = {"1", "2", "3", "4",          "5",         "6",         "7",       "8",
                          "9", ".", "0", tr("Delete"), tr("Clear"), tr("Watch"), tr("Back")};
    const float left = body.x + (body.w - 3.0f * kKeyW - 2.0f * kGap) * 0.5f;
    // Drawn mirrored in RTL: the column turned so that 1 still lands on the left.
    const bool rtl = interface_rtl();
    for (int i = 0; i < 15; ++i)
    {
        const int column = rtl ? 2 - i % 3 : i % 3;
        const Rect key{left + static_cast<float>(column) * (kKeyW + kGap),
                       body.y + 100.0f + static_cast<float>(i / 3) * (kKeyH + kGap), kKeyW, kKeyH};
        const bool here = i == number_key_;
        if (here && shared_.sheet_focused)
            draw_focus(draw, key, metric::radius, FocusKind::small, shared_.focus_pop.value());
        draw.rounded_rect(key, metric::radius, here ? tone::cream : tone::s1);
        ui::text(draw, fonts.semibold, fonts.semibold.font->fit(keys[i], 28.0f, kKeyW - 16.0f),
                 key.cx(), baseline_for(key.cy(), 28.0f), 28.0f, here ? tone::ink : tone::cream,
                 gfx::Align::center);
    }
}

void LibrarySheet::update(float dt)
{
    if (sheet_.is_open() && (dirty_ || seen_revision_ != shared_.model.revision()))
        sync();
    sheet_.update(dt, shared_.settings.reduced_motion);
}

void LibrarySheet::draw(ui::Canvas &canvas) const
{
    if (!sheet_.visible())
        return;
    if (number_pad_)
    {
        sheet_.draw(canvas.list, canvas.fonts, shared_.focus_pop.value(), shared_.sheet_focused,
                    [this, &canvas](gfx::DrawList &list, const Rect &body)
                    { draw_number_pad(list, canvas.fonts, body); });
        return;
    }
    sheet_.draw(canvas.list, canvas.fonts, shared_.focus_pop.value(), shared_.sheet_focused);
}

void LibrarySheet::hints(widgets::HintBar &bar) const
{
    if (!sheet_.is_open())
        return;
    if (number_pad_)
    {
        bar.add(ui::Button::cross, tr("Choose"));
        bar.add(ui::Button::square, tr("Delete"));
        bar.add(ui::Button::circle, tr("Back"));
        return;
    }
    if (channel_options_)
    {
        if (!hidden_list_)
            bar.add(ui::Button::cross, tr("Choose"));
        else if (!values_.empty())
            bar.add(ui::Button::cross, tr("Show channel"));
        bar.add(ui::Button::circle, tr("Back"));
        return;
    }
    // Only what works on the focused row: "All" can't be deleted, hidden or locked.
    const int at = sheet_.focus();
    const bool row = at > 0 || (!folders_ && !category_path_.empty());
    bar.add(ui::Button::cross, tr("Open"));
    if (folders_)
    {
        if (row)
            bar.add(ui::Button::square, tr("Delete folder"));
        bar.add(ui::Button::triangle, tr("New favorite folder"));
        if (row && !channel_.empty())
            bar.add(ui::Button::r1, tr("Add or remove channel"));
    }
    else if (row)
    {
        bar.add(ui::Button::square, tr("Show or hide"));
        bar.add(ui::Button::triangle, tr("Protection"));
    }
    bar.add(ui::Button::l1, tr("Channel options"));
    if (allow_play_ && !folders_)
        bar.add(ui::Button::r1, tr("Channel number"));
    bar.add(ui::Button::circle, tr("Back"));
}
} // namespace ptv
