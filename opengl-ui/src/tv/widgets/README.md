# widgets

- Components here include only `widgets`, `i18n`, `domain`, `infra` and `common`: never a presenter or Model (`tools/layers.txt`).
- They read a `UiContext` and the view structs presenters fill; they keep no pointer into `UiSession` or `App`.
- `handle()` returns false at a component's edge, and only a layer (sheet, dialog, keyboard) consumes Back.
- Colours, sizes and pace come from `tokens.hpp` (`tone::`, `metric::`, `motion::`); only `tokens.cpp` makes a colour from a hex value.
- A source dot never stands alone; its name is always beside it (dots 5–8 differ only in lightness).
- One focus ring: `draw_focus()` (`focus.hpp`); kit components draw the same outline from the theme, and only while they hold focus (`kit_highlight()`). Any press cuts a tween (`motion.hpp`); reduce motion stops it.
- A button that disables itself keeps the focus until the next arrow; one disabled from elsewhere hands it on; one that stops later is `busy` (`button.hpp`).
- Lists and grids read rows through a `WindowSource` (`list.hpp`): only the rows in view (and those a glide still shows), the row each side and one page ahead are read, drawn and asked for art, in that order; a paged source answers `row()` false and draws a skeleton, and says it has ended by answering a known size. Grids never wrap; L2/R2 page one screen (`Pager`), with the tab cue; a page pressed at the end refuses, a held one bumps.
- Long text: `…` out of focus; in focus it scrolls after 1 s at 70 px/s, rests at the end, fades at a cut edge and stops after three loops; with reduce motion it wraps to two lines (or keeps the `…` where there is no room) (`marquee.hpp`).
- Letter jump (`letter_jump.hpp`): `#` and A–Z, 9 keys a row, a layer over the list; Cross jumps, Back closes; arrows stop at a row's ends; Latin order in RTL. Offered only when two letters or more lead somewhere, and in Live TV only for a list in the order of names; otherwise the edge refuses. On demand opens it under any sort: another sort turns to title order while it is open (a note says so), Back restores the sort and the place, Cross keeps title order.
- Chips (`chips.hpp`) are keyed: chips that arrive, load or disable never move the focus or the focused chip's place; a disabled chip is skipped, and one lost hands the focus to the next (the previous at the end). L1/R1 wrap and flip in RTL. The edge with more chips fades. No counts on chips.
- One hint bar a screen, at most six hints, no slashes (`hints.hpp`): the top layer's hints replace the screen's.
- Rows (`row.hpp`): label, source dot, chevron (drawn, so it mirrors in RTL). Source groups (`source_groups.hpp`) show headers only for two sources or more; Cross on a header opens or closes it and the focus stays there; L1/R1 jump between headers.
- A wait shows by `LoadTimer` from the Model's start time: nothing, then a skeleton or spinner, then past 10 s a bar with Cancel (`progress.hpp`). An empty state is one of the five (`empty_state.hpp`), never while its list loads.
