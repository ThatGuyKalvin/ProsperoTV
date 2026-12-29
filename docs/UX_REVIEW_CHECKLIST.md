# UX review checklist

Tick every item for each UI change; each one is checkable from a screenshot
(`tools/dev.sh preview`, `tools/dev.sh compare`) or the diff. Rules and
reasons: [UX guidelines](UX_GUIDELINES.md).

**Messages**

1. Nothing about the system shows when things work: no status line, no
   explanation of how the app works.
2. Nothing is shown for waits under 1 s; 1–10 s is a skeleton or spinner;
   over 10 s a named bar plus Cancel.
3. Time left or totals appear only when known; progress never goes backwards.
4. No count except final search results or progress over 10 s.
5. Only the header corner shows app-wide state, in one or two words, with
   no source name; it fits 360 px or ends with `…`.
6. No error toast; every toast confirms the user's own action, has no button
   and no full stop.
7. A dialog appears only for a decision or a blocking failure, with ≤ 3 verb
   buttons.
8. No message takes focus unless it is a dialog.
9. Failures read "Couldn't <verb> <thing>", with Try again; no codes,
   diagnostics, "Error", "Failed" or "Unable to".
10. The right one of five empty states: no source (Add source), every
    source off (Go to Sources), no list yet
    (skeleton, then bar, then "Couldn't get …" + Try again), no results
    (suggestion), filtered out (Clear filters); never empty while loading.
11. Source state shows on its Sources row in the glossary's words
    ("Ready · Updated 10:42", "Refreshing", "Couldn't sign in · List from 27 Dec",
    "Off").

**Words**

12. Terms match the term list: Refresh for lists, Update only for the app,
    Source, Channels, Movies, Series, Guide, Favorites, Search, Cancel,
    Try again.
13. US spelling (Favorites, Program, Canceled).
14. `…` not `...`; separator ` · `; no slashes in labels or hints; no full
    stop in titles, buttons, hints, toasts or the corner.
15. No new hand-formatted numbers or dates (use the helpers once they
    exist); plural forms; no zero counts, no hand-made K or M.
16. Only invented names in examples, tests and snapshots.

**TV**

17. Exactly one visible focus: scale plus an outline ≥ 3:1.
18. Each new screen or layer opens with focus on the most likely action.
19. Back from every new layer returns one layer and keeps focus where it was.
20. Back never undoes a choice, switches tab, or cancels a download, save or
    transfer; only Cancel stops work.
21. Returning to a screen restores the exact focused item and scroll, also
    after playback deep in a large list.
22. Every item is reachable by D-pad; grids don't wrap.
23. Controller mapping as in the guidelines; every shortcut is also reachable
    on screen.
24. ≤ 6 hints and one hint bar per screen; no overlapping text.
25. Body ≥ 28 px, secondary ≥ 24 px at 1080p; text and focusable items
    inside the 96 × 54 px safe area.
26. Color never carries meaning alone.
27. Motion is 100–250 ms, any press cuts it short, Reduce motion turns it off.

**Languages**

28. All new strings go through `tr()` as whole phrases, in all 9 languages
    (en, es, fr, de, it, pt, nl, ar, he).
29. German fits (longest string tested); Arabic and Hebrew mirrored.
