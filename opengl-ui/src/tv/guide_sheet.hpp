// ProsperoTV - Channel and time grid.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"

namespace ptv
{
class GuideSheet
{
  public:
    explicit GuideSheet(Shared &shared) : shared_(shared)
    {
    }
    void open(std::string_view channel, ui::Feedback &feedback, std::int64_t time = 0);
    // Straight to Scheduled programs (a recording dialog's Choose).
    void open_jobs(ui::Feedback &feedback)
    {
        open({}, feedback);
        jobs_ = true;
        action_row_ = 0;
    }
    bool is_open() const
    {
        return open_;
    }
    // Programme actions (or Scheduled programmes) open, and the focused row (for tests).
    bool in_actions() const
    {
        return actions_;
    }
    bool in_jobs() const
    {
        return jobs_;
    }
    unsigned action_row() const
    {
        return action_row_;
    }
    void dismiss()
    {
        open_ = false;
    }
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void update();
    void draw(ui::Canvas &canvas) const;
    void hints(widgets::HintBar &bar) const;
    unsigned row() const
    {
        return row_;
    }
    std::int64_t time() const
    {
        return time_;
    }

  private:
    const Programme *selected() const;
    void keep_in_view();
    Shared &shared_;
    bool open_ = false;
    bool actions_ = false, jobs_ = false;
    unsigned action_row_ = 0;
    unsigned row_ = 0, top_ = 0, revision_ = 0;
    std::string channel_;
    std::int64_t time_ = 0, left_ = 0;
};
} // namespace ptv
