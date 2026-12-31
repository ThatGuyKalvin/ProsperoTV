// ProsperoTV - A source form resumed from its draft: what is kept, Type and Cancel.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/shared.hpp"
#include "tv/widgets/field_message.hpp"

#include <string>
#include <vector>

namespace ptv
{

// Shown only while a resumed form waits, never between steps. A kept value is chosen to ask its
// step again; Type goes on where the form was left, Cancel drops the draft, Back keeps it.
class FormSheet
{
  public:
    explicit FormSheet(Shared &shared) : shared_(shared)
    {
    }
    // Follows the Model: open while a resumed form waits and no keyboard is up.
    void sync(bool keyboard, ui::Feedback &feedback);
    bool is_open() const
    {
        return open_;
    }
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void draw(ui::Canvas &canvas) const;
    void hints(widgets::HintBar &bar) const;

    // Tests: the rows as shown, and where the focus is (rows, then Type, then Cancel).
    struct Row
    {
        unsigned step = 0;
        std::string label, value;
    };
    const std::vector<Row> &rows() const
    {
        return rows_;
    }
    int focus() const
    {
        return focus_;
    }
    const std::string &title() const
    {
        return title_;
    }
    const std::string &error() const
    {
        return error_;
    }

  private:
    void rebuild();
    int type_button() const
    {
        return static_cast<int>(rows_.size());
    }

    Shared &shared_;
    bool open_ = false;
    std::vector<Row> rows_;
    int focus_ = 0;
    std::string title_, error_;
    widgets::FieldView field_; // the refused step, with its message
};

} // namespace ptv
