// ProsperoTV - A form field and its message: the field-validation pattern.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace ptv::widgets
{

// Why the field's value was refused, in one line; never a toast or a dialog.
struct FieldMessage
{
    std::string text;
};

struct FieldView
{
    std::string label; // the message is read with it, right under the field
    std::string value; // as typed; never a password's text
    std::optional<FieldMessage> message;
};

// What problem text may sit on (3e: never surface_high).
enum class ProblemSurface : std::uint8_t
{
    s1,
    s2,
};
Color problem_surface(ProblemSurface surface);

inline constexpr float kFieldBox = 72.0f;
inline constexpr float kFieldLabel = 24.0f;
inline constexpr float kFieldText = 28.0f;
inline constexpr float kFieldMessage = 24.0f;

// Label, box and, with a problem, the message line: from the label's top.
float field_height(const FieldView &field);
// The box a field draws, `top` being the label's top.
Rect field_box(float x, float top, float width);
// The label, the value in its box with a 2 px underline (field_error under a problem), then the
// icon and the message in cream on its own surface.
void draw_field(gfx::DrawList &list, const ui::Fonts &fonts, float x, float top, float width,
                const FieldView &field);
// The icon and problem text on `surface`, in at most `lines` lines; returns the height.
float draw_problem(gfx::DrawList &list, const ui::Fonts &fonts, float x, float top, float width,
                   std::string_view text, ProblemSurface surface, int lines = 1);

} // namespace ptv::widgets
