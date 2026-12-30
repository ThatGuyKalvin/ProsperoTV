// ProsperoTV - Tweens that keep the motion rules: any press cuts them, reduce motion stops them.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

namespace ptv::motion
{

// True when the frame holds a fresh press or arrow: whatever is moving ends at once.
bool pressed(const InputFrame &input);

// 0 to 1 over `seconds`, eased out. Reduce motion and cut() both put it at its end.
class Tween
{
  public:
    void start(float seconds);
    void update(float dt, bool reduce_motion);
    void cut()
    {
        elapsed_ = seconds_;
    }
    bool running() const
    {
        return elapsed_ < seconds_;
    }
    float value() const;

  private:
    float seconds_ = 0.0f;
    float elapsed_ = 0.0f;
};

} // namespace ptv::motion
