# widgets

- Components here include only `widgets`, `i18n`, `domain`, `infra` and `common`: never a presenter or Model (`tools/layers.txt`).
- They read a `UiContext` and the view structs presenters fill; they keep no pointer into `UiSession` or `App`.
- `handle()` returns false at a component's edge, and only a layer (sheet, dialog, keyboard) consumes Back.
- Colours, sizes and pace come from `tokens.hpp` (`tone::`, `metric::`, `motion::`); only `tokens.cpp` makes a colour from a hex value.
- A source dot never stands alone; its name is always beside it (dots 5–8 differ only in lightness).
- One focus ring: `draw_focus()` (`focus.hpp`); kit components draw the same outline from the theme, and only while they hold focus (`kit_highlight()`). Any press cuts a tween (`motion.hpp`); reduce motion stops it.
- A button that disables itself keeps the focus until the next arrow; one disabled from elsewhere hands it on; one that stops later is `busy` (`button.hpp`).
