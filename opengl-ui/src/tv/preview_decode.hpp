// ProsperoTV - The preview decoder port and its colour conversion.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/art_pixels.hpp"
#include "tv/play_request.hpp"
#include "iptv_native_backend.h"

namespace iptv::http
{
struct RequestControl;
}

namespace ptv
{
struct PreviewAudio;
struct ProbeResult;

// Linear 4:2:0 to an aspect-correct RGBA picture, up to 960 x 540 for multiview.
bool preview_pixels(const iptv_native_picture_t &picture, ImagePixels *pixels,
                    unsigned max_width = 640);
} // namespace ptv

namespace ptv::platform
{
// Owns an independent connection and decoder until cancellation or failure.
// The callback runs on the decoder thread. Audio is opt-in for multiview;
// ordinary menu previews pass null and never open an audio port.
void preview(const PlayRequest &request, const iptv::http::RequestControl &control,
             void (*picture)(void *, const iptv_native_picture_t *), void *context,
             PreviewAudio *audio = nullptr, ProbeResult *probe = nullptr);
} // namespace ptv::platform
