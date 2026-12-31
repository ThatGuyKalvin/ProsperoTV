// ProsperoTV - Channel and time grid.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"
#include "tv/widgets/sheet.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ptv
{
class GuideSheet
{
  public:
    explicit GuideSheet(Shared &shared) : shared_(shared)
    {
        menu_.set_fonts(shared.fonts);
    }
    void open(std::string_view channel, ui::Feedback &feedback, std::int64_t time = 0);
    // Straight to Scheduled programs (a recording dialog's Choose).
    void open_jobs(ui::Feedback &feedback)
    {
        open({}, feedback);
        jobs_ = true;
        sync_menu(true, 0);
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
        return static_cast<unsigned>(std::max(0, menu_.focus()));
    }
    const widgets::Sheet &menu() const
    {
        return menu_;
    }
    void dismiss()
    {
        open_ = false;
        actions_ = jobs_ = false;
        menu_.dismiss();
        page_.dismiss();
    }
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void update(float dt = 0.0f);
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
    // The actions or the scheduled programs in the sheet; `level`: newly shown, focus there.
    void sync_menu(bool level, int focus = 0);
    std::string jobs_seen_;
    std::vector<std::int64_t> job_ids_; // the jobs' ids, by item
    widgets::Sheet menu_;
    widgets::Panel page_;
    Shared &shared_;
    bool open_ = false;
    bool actions_ = false, jobs_ = false;
    unsigned row_ = 0, top_ = 0, revision_ = 0;
    std::string channel_;
    std::int64_t time_ = 0, left_ = 0;
};
} // namespace ptv
