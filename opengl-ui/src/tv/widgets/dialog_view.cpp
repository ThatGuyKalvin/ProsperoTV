// ProsperoTV - A blocking message as the kit's dialog.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/dialog_view.hpp"

#include "tv/i18n.hpp"

#include <algorithm>

namespace ptv::widgets
{

DialogView problem(std::string title, std::string body)
{
    DialogView view;
    view.title = std::move(title);
    view.body = std::move(body);
    return view;
}

DialogView decision(std::string title, std::string body, DialogVerb act)
{
    DialogView view = problem(std::move(title), std::move(body));
    view.verbs = {std::move(act), {tr("Cancel"), Verb::back}};
    view.focus = 1; // the safe choice
    return view;
}

ui::DialogContent dialog_content(const DialogView &view)
{
    ui::DialogContent content;
    content.icon = ui::StatusKind::none;
    content.title = view.title;
    content.body = view.body;
    const std::size_t count = std::min(view.verbs.size(), kMaxVerbs);
    for (std::size_t i = 0; i < count; ++i)
        content.buttons.push_back({view.verbs[i].label,
                                   i == view.focus ? ui::ButtonKind::primary
                                                   : ui::ButtonKind::secondary,
                                   view.verbs[i].destructive});
    content.default_button =
        count == 0 ? 0 : static_cast<int>(std::min<std::size_t>(view.focus, count - 1));
    return content;
}

void follow_focus(ui::Dialog &dialog)
{
    const auto &content = dialog.content();
    const int focus = dialog.focus();
    bool stale = false;
    for (std::size_t i = 0; i < content.buttons.size(); ++i)
        stale = stale || ((content.buttons[i].kind == ui::ButtonKind::primary) !=
                          (static_cast<int>(i) == focus));
    if (!stale)
        return;
    ui::DialogContent next = content;
    for (std::size_t i = 0; i < next.buttons.size(); ++i)
        next.buttons[i].kind =
            static_cast<int>(i) == focus ? ui::ButtonKind::primary : ui::ButtonKind::secondary;
    next.default_button = focus;
    dialog.set_content(std::move(next));
}

} // namespace ptv::widgets
