// ProsperoTV - The words for a source's settings, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/source_text.hpp"
#include "tv/i18n.hpp"

namespace ptv
{
const char *schedule_text(RefreshSchedule schedule)
{
    switch (schedule)
    {
    case RefreshSchedule::weekly:
        return tr("Weekly");
    case RefreshSchedule::manual:
        return tr("Only when asked");
    default:
        return tr("Daily");
    }
}
} // namespace ptv
