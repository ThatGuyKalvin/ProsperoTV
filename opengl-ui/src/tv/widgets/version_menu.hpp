// ProsperoTV - The Version menu: the copies of one title, under the provider's own names.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/widgets/sheet.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ptv::widgets
{

struct VersionItem
{
    std::string title; // the provider's own title, never cleaned
    std::string_view source;
    std::string category;
    std::string seasons; // "S1–S3", series only
    std::string tell;    // what sets it apart: "MKV · Added 3 May", else "Copy 2"
    Color dot;
    bool current = false;
    std::string_view problem;
};

// One item each: the title, then "source · category · seasons · tell" (the range isolated in RTL),
// the problem after it; ✓ on the current one. Item ids are the versions' indexes.
std::vector<MenuItem> version_items(std::span<const VersionItem> versions);
// "Versions", the item's title under it, the focus on the current version.
void open_versions(Sheet &sheet, std::string_view item_title,
                   std::span<const VersionItem> versions);
// The button: "Version · Kestrel · Lantern Bay" for a movie, "Version · Lantern Bay" for a series.
std::string version_label(std::string_view source, std::string_view title, bool series,
                          std::string_view tell = {});

} // namespace ptv::widgets
