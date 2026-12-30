// ProsperoTV - The preview decoder's colour conversion into ImagePixels.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/preview_decode.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace ptv
{
bool preview_pixels(const iptv_native_picture_t &p, ImagePixels *pixels, unsigned max_width)
{
    if (!max_width || max_width > 960 || !pixels || !p.data || !p.width || !p.height ||
        p.width > 3840 || p.height > 2160 || p.pitch < p.width || p.pitch > 4096 || (p.pitch & 1) ||
        p.surface_height < p.height || p.surface_height > 2304 ||
        (p.bit_depth != 8 && p.bit_depth != 10))
        return false;
    const unsigned component = p.bit_depth == 10 ? 2 : 1;
    const std::size_t luma = std::size_t(p.pitch) * p.surface_height;
    const std::size_t needed =
        (luma + std::size_t(p.pitch) * ((p.surface_height + 1) / 2)) * component;
    if (p.bytes < needed)
        return false;
    const float scale =
        std::min({1.0f, float(max_width) / p.width, (max_width * 9.0f / 16) / p.height});
    pixels->width = std::max(1, static_cast<int>(p.width * scale));
    pixels->height = std::max(1, static_cast<int>(p.height * scale));
    pixels->rgba.resize(std::size_t(pixels->width) * pixels->height * 4);
    const auto *source = static_cast<const std::uint8_t *>(p.data);
    const auto sample = [&](std::size_t offset) -> int
    {
        if (component == 1)
            return source[offset];
        // VideoDec2 returns low-aligned ten-bit words, unlike standard P010.
        return (unsigned(source[offset * 2]) | (unsigned(source[offset * 2 + 1]) << 8)) & 1023u;
    };
    const auto byte = [](int value)
    { return static_cast<std::uint8_t>(std::clamp(value, 0, 255)); };
    for (int y = 0; y < pixels->height; ++y)
    {
        const unsigned sy = unsigned(y) * p.height / unsigned(pixels->height);
        for (int x = 0; x < pixels->width; ++x)
        {
            const unsigned sx = unsigned(x) * p.width / unsigned(pixels->width);
            const int raw_y = sample(std::size_t(sy) * p.pitch + sx);
            const std::size_t uv = luma + std::size_t(sy / 2) * p.pitch + (sx & ~1u);
            const int raw_u = sample(uv), raw_v = sample(uv + 1);
            auto *out = pixels->rgba.data() + (std::size_t(y) * pixels->width + x) * 4;
            if (component == 2 && (iptv_color_is_hdr10(p.color) || iptv_color_is_hlg(p.color)))
            {
                const float y = float(raw_y - 64) / 876, cb = float(raw_u - 512) / 896,
                            cr = float(raw_v - 512) / 896;
                const auto convert =
                    iptv_color_is_hlg(p.color) ? iptv_color_hlg_to_srgb : iptv_color_pq_to_srgb;
                convert(y + 1.4746f * cr, y - .164553f * cb - .571353f * cr, y + 1.8814f * cb, out);
                out[3] = 255;
                continue;
            }
            const unsigned shift = component == 2 ? 2 : 0;
            const int yy = (raw_y >> shift) - 16, u = (raw_u >> shift) - 128,
                      v = (raw_v >> shift) - 128;
            // Broadcast HD uses limited-range BT.709; SD uses BT.601.
            const bool hd = p.width >= 1280 || p.height > 576;
            out[0] = byte((298 * yy + (hd ? 459 : 409) * v + 128) >> 8);
            out[1] = byte((298 * yy - (hd ? 55 : 100) * u - (hd ? 136 : 208) * v + 128) >> 8);
            out[2] = byte((298 * yy + (hd ? 541 : 516) * u + 128) >> 8);
            out[3] = 255;
        }
    }
    return true;
}
} // namespace ptv
