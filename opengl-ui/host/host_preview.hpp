// ProsperoTV - Preview controls for host tests.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace host
{
// `moving` false: every frame is the first one, so a picture shows the same whenever it is taken.
void set_preview(bool enabled, bool moving = true);
void set_preview_probe(int outcome, int http = 0, unsigned delay_ms = 0);
unsigned preview_starts();
unsigned preview_stops();
} // namespace host
