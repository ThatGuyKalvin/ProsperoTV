// ProsperoTV - A source's saved list is read off the UI thread: tests wait for it here.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/model.hpp"
#include <chrono>
#include <thread>

// Until the list of the source in use is on screen. Longer for the longest lists alone.
inline bool list_shown(ptv::Model &model, std::chrono::seconds limit = std::chrono::seconds(20))
{
    const auto until = std::chrono::steady_clock::now() + limit;
    while (model.opening() && std::chrono::steady_clock::now() < until)
    {
        model.poll();
        std::this_thread::yield();
    }
    return !model.opening();
}
// Until the update that was asked for is on its way: it waits for the open's memory.
inline bool downloading(ptv::Model &model)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (model.refreshing() && !model.refresh_running() &&
           std::chrono::steady_clock::now() < until)
    {
        model.poll();
        std::this_thread::yield();
    }
    return model.refresh_running();
}
// Until everything read for the list on screen is in, what playback found out included.
inline bool all_read(ptv::Model &model)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (model.reading() && std::chrono::steady_clock::now() < until)
    {
        model.poll();
        std::this_thread::yield();
    }
    return !model.reading();
}
inline bool opened(ptv::Model &model, std::chrono::seconds limit = std::chrono::seconds(20))
{
    return model.open() && list_shown(model, limit);
}
