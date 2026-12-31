// ProsperoTV - The Version menu.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/version_menu.hpp"

#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"

namespace ptv::widgets
{

std::vector<MenuItem> version_items(std::span<const VersionItem> versions)
{
    std::vector<MenuItem> items;
    items.reserve(versions.size());
    for (std::size_t i = 0; i < versions.size(); ++i)
    {
        const VersionItem &version = versions[i];
        MenuItem item;
        item.label = version.title;
        std::string detail(version.source);
        const auto isolated = [](const std::string &text)
        { return text.empty() ? std::string() : locale::isolate(text); };
        for (const std::string &part :
             {version.category, isolated(version.seasons), isolated(version.tell)})
            if (!part.empty())
                detail += (detail.empty() ? "" : " · ") + part;
        item.detail = std::move(detail);
        item.problem = std::string(version.problem);
        item.dot = version.dot;
        item.checked = version.current;
        item.id = static_cast<int>(i);
        items.push_back(std::move(item));
    }
    return items;
}

void open_versions(Sheet &sheet, std::string_view item_title,
                   std::span<const VersionItem> versions)
{
    int focus = -1;
    for (std::size_t i = 0; i < versions.size(); ++i)
        if (versions[i].current)
            focus = static_cast<int>(i);
    sheet.open(tr("Versions"), std::string(item_title), version_items(versions), focus);
}

std::string version_label(std::string_view source, std::string_view title, bool series,
                          std::string_view tell)
{
    std::string label = tr("Version");
    // Each name isolated: a provider's title keeps its own direction in RTL.
    if (!series && !source.empty())
        label += " · " + locale::isolate(std::string(source));
    if (!title.empty())
        label += " · " + locale::isolate(std::string(title));
    if (!tell.empty())
        label += " · " + locale::isolate(std::string(tell));
    return label;
}

} // namespace ptv::widgets
