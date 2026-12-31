// ProsperoTV - The sheet: a menu from the end side; and the frame of a layer too wide for one.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"
#include "tv/widgets/hints.hpp"
#include "tv/widgets/menu_item.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ptv::widgets
{

// Opening and closing: 0 to 1 over motion::panel, eased; any press cuts it, reduce motion skips it.
class LayerMotion
{
  public:
    void show()
    {
        target_ = 1.0f;
    }
    void hide()
    {
        target_ = 0.0f;
    }
    void snap()
    {
        value_ = target_;
    }
    void update(float dt, bool reduce_motion);
    bool shown() const
    {
        return target_ > 0.0f;
    }
    bool visible() const
    {
        return value_ > 0.0f || target_ > 0.0f;
    }
    float value() const; // eased

  private:
    float target_ = 0.0f;
    float value_ = 0.0f;
};

enum class SheetEvent : std::uint8_t
{
    none,    // not the sheet's: the owner may use it (Square, Triangle, L1)
    moved,   // the focus went to another item
    refused, // an arrow at an end
    chosen,  // Cross on an item; it closed unless the item stays
    closed,  // Back or Options: the opener has the focus again
};

// From the end side (the right, the left in RTL: the list is mirrored), 680 px wide, over a
// scrim. Section headers and disabled items never take the focus. Only Back and Options close it.
class Sheet
{
  public:
    static constexpr float kWidth = 680.0f;
    static constexpr float kPad = 40.0f;
    // The end side: the focus ring (8 px out) stops at the screen's safe edge, 96 px in.
    static constexpr float kEndPad = 104.0f;
    static constexpr float kBottom = 975.0f; // the hint bar is under it

    // focus: an index; -1 or one that takes no focus picks the first that does.
    void open(std::string title, std::string subtitle, std::vector<MenuItem> items,
              int focus = -1);
    // Another level inside the open sheet: no slide.
    void show(std::string title, std::string subtitle, std::vector<MenuItem> items,
              int focus = -1);
    // The same level, its items again: the focus stays on its id, else its place.
    void set_items(std::vector<MenuItem> items);
    void set_subtitle(std::string subtitle)
    {
        subtitle_ = std::move(subtitle);
        measure();
    }
    // The faces the subtitle is measured with as it is set, so the first frame's layout is right.
    void set_fonts(const ui::Fonts &fonts)
    {
        fonts_ = &fonts;
    }
    void close(); // slides out
    void dismiss();
    bool is_open() const
    {
        return open_;
    }
    bool visible() const
    {
        return motion_.visible();
    }

    SheetEvent handle(const InputFrame &input, ui::Feedback &feedback);
    void update(float dt, bool reduce_motion);

    // The focused item's index, -1 when none takes the focus.
    int focus() const
    {
        return focus_;
    }
    void set_focus(int index);
    const MenuItem *focused() const;
    // The item Cross last ran.
    int chosen() const
    {
        return chosen_;
    }
    const std::vector<MenuItem> &items() const
    {
        return items_;
    }
    const std::string &title() const
    {
        return title_;
    }
    const std::string &subtitle() const
    {
        return subtitle_;
    }
    // Where the panel rests, in the layout's direction.
    static Rect panel();
    // Under the title and the subtitle: content that is not items draws here.
    Rect body() const;
    // An item's rest place, or an empty rect when it is scrolled out.
    Rect item_rect(int index) const;

    // The scrim, the panel, the title and the items; `content`, when given, in body() with the
    // panel's slide. `focused`: nothing above the sheet holds the focus.
    void draw(gfx::DrawList &list, const ui::Fonts &fonts, float pop, bool focused = true,
              const std::function<void(gfx::DrawList &, const Rect &)> &content = {}) const;
    // Cross with its word, then Back.
    void hints(HintBar &bar, const char *cross) const;

  private:
    int step(int from, int direction) const;
    void keep_in_view();
    float header() const;
    float slide() const;

    std::string title_, subtitle_;
    std::vector<MenuItem> items_;
    int focus_ = -1, top_ = 0, chosen_ = -1;
    bool open_ = false;
    LayerMotion motion_;
    // The subtitle's lines: two at most, the second cut with an ellipsis.
    std::vector<std::string> subtitle_lines(const ui::Fonts &fonts) const;
    void measure();
    const ui::Fonts *fonts_ = nullptr;
    int subtitle_lines_ = 1;
};

// A layer whose content is too wide for a sheet (a QR code, the update, the guide): the scrim and
// a glass panel, faded and grown in with the sheet's pace. The owner draws the content.
struct PanelLook
{
    float scrim = 0.88f;       // over the screen, in night
    bool glass = true;         // frosted glass; false: `fill`, flat
    Color fill{};              // the flat panel's colour
    float radius = 28.0f;
};

class Panel
{
  public:
    void open()
    {
        motion_.show();
    }
    void close()
    {
        motion_.hide();
    }
    void dismiss()
    {
        motion_.hide();
        motion_.snap();
    }
    bool is_open() const
    {
        return motion_.shown();
    }
    bool visible() const
    {
        return motion_.visible();
    }
    // Cuts the motion on a press.
    void handle(const InputFrame &input);
    void update(float dt, bool reduce_motion)
    {
        motion_.update(dt, reduce_motion);
    }
    float amount() const
    {
        return motion_.value();
    }

    // Draws the scrim and the panel at `amount`, then leaves the panel's fade and growth on the
    // list for the content: end() takes them off.
    static void begin(ui::Canvas &canvas, const ui::Theme &theme, const Rect &panel,
                      const PanelLook &look, float amount);
    static void end(gfx::DrawList &list);
    void begin(ui::Canvas &canvas, const ui::Theme &theme, const Rect &panel,
               const PanelLook &look = {}) const
    {
        begin(canvas, theme, panel, look, amount());
    }

  private:
    LayerMotion motion_;
};

} // namespace ptv::widgets
