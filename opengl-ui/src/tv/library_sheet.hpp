// ProsperoTV - Provider categories and favorite folders.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "tv/shared.hpp"
#include "tv/text_input.hpp"
#include "tv/widgets/sheet.hpp"

namespace ptv
{
class LibrarySheet
{
  public:
    LibrarySheet(Shared &shared, TextInput &text);
    void open(bool folders, std::string channel, ui::Feedback &feedback, bool allow_play = true);
    bool is_open() const
    {
        return sheet_.is_open();
    }
    // Tests: the items as drawn, and the focused one.
    const widgets::Sheet &sheet() const
    {
        return sheet_;
    }
    void dismiss();
    // The answer to the Delete folder dialog.
    void remove_folder(const std::string &folder, ui::Feedback &feedback);
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void update(float dt);
    void draw(ui::Canvas &canvas) const;
    void hints(widgets::HintBar &bar) const;

  private:
    // The items again; `level`: a new level (another title, the focus at `focus`).
    void sync(bool level = false, int focus = 0);
    void handle_number_pad(const InputFrame &input, ui::Feedback &feedback);
    void draw_number_pad(gfx::DrawList &list, const ui::Fonts &fonts, const Rect &body) const;
    void handle_channel_options(const InputFrame &input, ui::Feedback &feedback);
    void renamed_channel(const std::string *text);
    bool channel_options_ = false;
    int opener_row_ = 0; // the categories' row Channel options opened from
    bool hidden_list_ = false;
    std::int64_t editing_source_ = 0;
    bool number_pad_ = false;
    bool allow_play_ = true;
    int number_key_ = 0;
    std::string number_;
    void named(const std::string *text);
    Shared &shared_;
    TextInput &text_;
    std::uint32_t asked_ = 0; // the keyboard request this sheet opened
    widgets::Sheet sheet_;
    bool folders_ = false;
    bool dirty_ = false;
    unsigned seen_revision_ = 0;
    std::vector<std::string> values_;
    std::vector<bool> branches_;
    std::string category_path_;
    std::string channel_;
};
} // namespace ptv
