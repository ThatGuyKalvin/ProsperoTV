// ProsperoTV - Tweens that keep the motion rules.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/motion.hpp"

namespace ptv::motion
{

bool pressed(const InputFrame &input)
{
    return input.pressed != 0 || (input.nav != Direction::none && !input.nav_repeat);
}

void Tween::start(float seconds)
{
    seconds_ = seconds > 0.0f ? seconds : 0.0f;
    elapsed_ = 0.0f;
}

void Tween::update(float dt, bool reduce_motion)
{
    if (reduce_motion)
        cut();
    else if (running())
        elapsed_ = elapsed_ + dt < seconds_ ? elapsed_ + dt : seconds_;
}

float Tween::value() const
{
    return running() ? tween::cubic_out(elapsed_ / seconds_) : 1.0f;
}

} // namespace ptv::motion
