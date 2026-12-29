// ProsperoTV - Deterministic preview frames for the host renderer and tests.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/preview.hpp"
#include "tv/source_check.hpp"
#include "tv/platform.hpp"
#include "host_preview.hpp"
#include <array>
#include <atomic>

namespace
{
std::atomic<bool> enabled{false}, moves{true};
std::atomic<unsigned> starts{0}, stops{0};
std::atomic<int> probe_kind{-1}, probe_status{0};
std::atomic<unsigned> probe_delay{0};
} // namespace
namespace host
{
void set_preview(bool value, bool moving)
{
    enabled.store(value);
    moves.store(moving);
    probe_kind.store(-1);
    starts.store(0);
    stops.store(0);
}
void set_preview_probe(int outcome, int http, unsigned delay_ms)
{
    probe_kind.store(outcome);
    probe_status.store(http);
    probe_delay.store(delay_ms);
}
unsigned preview_starts()
{
    return starts.load();
}
unsigned preview_stops()
{
    return stops.load();
}
} // namespace host
namespace ptv::platform
{
void preview(const PlayRequest &, const iptv::http::RequestControl &control,
             void (*picture)(void *, const iptv_native_picture_t *), void *context,
             PreviewAudio *audio, ProbeResult *probe)
{
    if (probe)
        *probe = {};
    if (probe && probe_kind.load() >= 0)
    {
        ++starts;
        for (unsigned i = 0; i < probe_delay.load() && !control.cancelled(control.context); i += 5)
            sleep_ms(5);
        *probe = {static_cast<ProbeOutcome>(probe_kind.load()), probe_status.load()};
        ++stops;
        return;
    }
    if (!enabled.load())
        return;
    ++starts;
    std::array<std::uint8_t, 96 * 54 * 3 / 2> nv12{};
    nv12.fill(128);
    unsigned frame = 0;
    while (!control.cancelled(control.context))
    {
        const unsigned shift = moves.load() ? frame : 0;
        if (audio)
        {
            if (audio->requested.load() && audio->claim())
                audio->active.store(true);
            else
                audio->release();
        }
        for (unsigned y = 0; y < 54; ++y)
            for (unsigned x = 0; x < 96; ++x)
                nv12[y * 96 + x] = static_cast<std::uint8_t>(32 + (x + y + shift) % 190);
        const iptv_native_picture_t p{
            nv12.data(), nv12.size(), 96, 54, 96, 54, 8, std::uint64_t(frame) * 20000, {}};
        picture(context, &p);
        ++frame;
        sleep_ms(20);
    }
    if (audio)
        audio->release();
    ++stops;
}
} // namespace ptv::platform
