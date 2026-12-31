# UX guidelines

How ProsperoTV looks, talks and responds to the controller. Every screen,
dialog, toast and string follows this page. Reviewers check each UI change
against [the review checklist](UX_REVIEW_CHECKLIST.md).

The app follows **Calm**: say nothing unless it matters. Sources adds one
thing to it: each source's state and last refresh on its own row.

Bracketed keys link to their source. *(own)* marks our own rule, where no
source states it. Sony's PS5 UI guidelines aren't public.

## Principles of Calm

1. **When things work, show nothing about the system.** No status lines, no
   "N titles". Silence is a valid state. [MS-PROG], [NNG-VIS]
2. **Saved content shows at once.** Its age shows only in Sources
   ("Updated 10:42"), never as a banner or a block. [HIG-ALERT], [WEBDEV-OFF]
3. **One status corner in the header**: one or two words, only while there is
   work you can feel or a problem. Fixed place, no flashing. [HIG-PROG],
   [MS-INFOBAR], [WCAG-413]
4. **Problems show where they affect you**: on the source's row in Sources and
   on the thing you tried to play. Never in a toast. [NNG-ERR], [NNG-IVN]
5. **No counts**, except search results once final and progress over 10 s.
   A count must help a decision. [BAYMARD], [NNG-PI]; the limit is *(own)*
6. **Toasts only confirm your own action** ("Added to Favorites").
   [FLUENT-TOAST], [MD1-SNACK]
7. **Dialogs only to decide or when you can't go on.** [HIG-ALERT], [NNG-ERR]
8. **Never explain on screen how the app works.** Keep TV text to a few
   words. [ATV], [FIRE]

## Messaging: which pattern when

Use the lightest one that works.

| Pattern | For | Rules |
| --- | --- | --- |
| Nothing | Background work you didn't start; success | Default. [MS-PROG] |
| Status corner | Any source refreshing; a source failed; no internet | One slot, highest priority first: "No internet" → "Couldn't refresh" → "Refreshing" *(own)*. Never names a source; the name is on its Sources row. Max width 360 px at 1080p; a longer translation ends with `…`. Appears only after 1 s; once shown, stays ≥ 1 s *(own, against flashing [MS-INFOBAR])*. A problem clears once Sources is opened and comes back at the next failed refresh; work clears when it ends. Never focusable. |
| Inline, on the thing | Empty, filtered, partial, failed list; a source's state | Replaces or sits on the affected area. Its button is reached by D-pad like any content. [CARBON-EMPTY], [ATL-MSG] |
| Dialog | A decision (remove a source); a failure that stops you (can't play) | Takes focus. One at a time. ≤ 3 buttons, each a verb. Focus on the safe or likely choice. [HIG-ALERT] |
| Toast | Confirming the user's own action only | One at a time; a new one replaces the old. 7 s [FLUENT-TOAST]. No actions, no focus, no errors, nothing that isn't also visible elsewhere [WCAG-221]. No full stop. *(TV rules: own)* |

Never steal focus for a message that doesn't block. [WCAG-413], [XAG-112]
No banners.

## Loading and progress

| Wait | Show |
| --- | --- |
| < 1 s | Nothing. [NNG-RT] |
| 1–10 s | Skeleton in the final layout for lists and pages; a spinner on the element for a single action. [NNG-SK], [HIG-LOAD] |
| > 10 s | A bar in place, named by its object ("Getting movies"), plus **Cancel**. [NNG-RT], [NNG-PI] |

- Time left or a total only when known ("About 1 minute"). Unknown size →
  indeterminate bar of the same shape. [HIG-PROG]
- Never backwards; one bar for the whole job, not one per step. Download,
  save and index are one step to the user; never name them. [MD1-PROG], [MS-PROG]
- Saved content present → show it; only the corner says "Refreshing".
- Never show an empty state while still loading. [NNG-EMPTY]
- Stalled → say so with "Couldn't …"; don't spin forever. [HIG-PROG]
- Back leaves a loading screen at once; the work carries on.

## States glossary

| State | Say | Don't say |
| --- | --- | --- |
| First load | Nothing (skeleton); after 10 s "Getting channels" / "Getting movies" + bar | Loading…, Please wait, Initializing, Reading, Fetching |
| Refreshing | Corner and Sources row: "Refreshing" | Updating, Syncing, Downloading playlist, An update is running |
| Stale / saved | Sources row: "Updated 10:42", "Updated yesterday", "List from 27 Dec" | Saved copy, Cached, Offline data, Showing the saved titles |
| Partial | One line above search results: "Willow's movies aren't in yet" | Partial results, Saved sources searched offline, silently fewer |
| Saving | Nothing; it is part of Refreshing. Own save > 1 s: toast "Saved" | Writing, Saving to disk, Persisting, Indexing |
| Queued | Sources row: "Waiting to refresh" (only if the user asked) | Queued, Pending, Scheduled job |
| Empty: no source | "Add a source to start watching" + **Add source** | No data, 0 titles, Nothing here |
| Empty: every source off | "All your sources are off" + **Go to Sources**, on every screen | Blank screens, No results, the no-source text |
| Empty: no list yet (a source exists, its first refresh hasn't finished) | Under 10 s: skeleton. Over 10 s: "Getting channels" + bar ([progress rules](#loading-and-progress)). Failed: inline "Couldn't get Willow's channels" (or movies, series; episodes: "Couldn't get the episodes") + **Try again**; the reason on its Sources row. Canceled: "Not refreshed yet" + **Refresh** on Home, Live TV and Movies alike, as on its row | The no-source text, 0 channels, an empty grid |
| Empty: no results | "No results for “xyz”" + a suggestion ("Check the spelling") | 0 results found, No matches in saved sources |
| Empty: filtered out | "Nothing here with these filters" + **Clear filters**; Favorites with none: "No favorites yet" / "Press Square on a channel to add it"; Recent or Most watched with none: "Nothing watched yet" / "Channels you watch show here"; parental rules: "Kids-only mode is on" or "Hidden by parental controls", never "has no"; categories the viewer hid (no parental rule): "Some categories are hidden"; nothing set to clear (an empty category): "Nothing in this list", no button | The no-source text |
| Offline | Corner: "No internet". Dialog body: "No internet connection." | Offline (alone), Network error, codes |
| Failed | "Couldn't <verb> <thing>" + **Try again**; body only if the user can act | Error, Failed, Oops, Something went wrong, Unable to, X could not be Y, Invalid, Sorry, codes |
| Canceled | Button **Cancel**; afterwards nothing, the previous state stays | Aborted, Stopped, Interrupted, a toast |
| Canceled first refresh (no list yet) | Sources row: "Not refreshed yet" + **Refresh** | Couldn't refresh, Ready, Failed |

Sources for the glossary: [NNG-PI], [HIG-WRITE], [GOVUK-ERR], [CARBON-EMPTY],
[NNG-EMPTY], [WEBDEV-OFF]; the words are *(own)*.

## Several sources

**Sources row** (one per source): name, kind, one state line. Kinds:
Playlist, Xtream account, Portal, HDHomeRun, Tvheadend.

| State line | When |
| --- | --- |
| Ready · Updated 10:42 | Last refresh worked (today: time; then "yesterday"; then the date) |
| Refreshing | A refresh runs |
| Couldn't sign in · List from 27 Dec | Refresh failed; the saved list is still browsable. Other reasons: "Couldn't refresh", "No internet" |
| Off | Turned off by the user |

Row actions: Refresh, Turn off / Turn on, Edit, Remove (dialog
"Remove Basalt?" / **Remove** / **Cancel**), Move up / Move down if order
matters. Color dot plus words, never the dot alone.

**Header corner**: "Refreshing" / "Couldn't refresh" (any number of
sources) / "No internet". Never a source name. See
[Messaging](#messaging-which-pattern-when).

**Play failure**: dialog "Couldn't play Harbour News" / "Basalt didn't
respond." / **Try again** / **Back**. Focus on Try again. No codes, no player
diagnostics.

**Search**: each result names its kind and source ("Live · Kestrel").

**Duplicates**: decided with the interface (Choice 2). Until then each copy is
listed with its source name.

## Words

One term per concept. [HIG-WRITE]

Movies and Series are separate top-level tabs, next to each other; there
is no combined On demand tab.

| Use | Not |
| --- | --- |
| Refresh, Refreshing (lists) | Update, Download again, Sync, Reload |
| Update (the app only) | Upgrade, Refresh |
| Source; its kind (Playlist, Xtream account, Portal) | list, library, catalog, provider, copy, Your playlist |
| Channels | streams, titles, channel list copy |
| Movies | films, titles |
| Series (the tab and the item) | Shows, TV shows, On demand |
| Guide; Program (one item in it) | Programme guide, EPG, XMLTV guide, schedules |
| Favorites | Favorite folders, Your favorites, Your favorite channels |
| Categories | Collection, group, Provider categories |
| Search | Find, Filter (for search) |
| Options (menus, the player's too) | Menu, Tracks |
| Cancel (stops work) | Abort, Stop, Back |
| Try again | Retry, Reload, Refresh |
| Couldn't … | Could not, Unable to, … failed |
| console | TV (for the PS5) |
| Hints: Cross names the action ("Watch", "Open", "Choose"); Circle is "Back" | Select, Close, Later, Live TV, Clear the search |

**Spelling: US English** for every English string: Favorites, Program,
Color, Normalize, Canceled. Rename a British key (`programme`, `cancelled`)
when it is touched; move its translations with it. Proper names
(Harbour News) stay as they are.

**Punctuation**

- `…`, never `...` (not `Loading title details...`).
- Separator ` · ` with single spaces (not `  ·  `, ` | `, ` / `).
- No slashes in labels or hints (not `Open / Watch`, `Show / Hide`); give
  each action its own hint.
- No full stop in titles, buttons, hints, toasts or the corner (not
  `Backup restored.`). Dialog bodies are sentences and end with one.
- Sentence case; no UPPERCASE kickers. Quote search terms with “ ”.

**Numbers**: one helper groups digits by language: en and ar "55,214",
de "55.214", fr "55 214" (narrow no-break space). Arabic and Hebrew use
Western digits. Plural forms from the catalog, never `N + tr(" titles")`. No
zero counts (`Recent 0`). No hand-made K or M. Numerals, not words.
[MS-NUM], [MDN-INTL]

**Dates and times**: one helper, in the language's date format ("27 Dec" in
these examples). Times are 24-hour in every language, English too, as the
interface shows them today. No ISO `2026-12-27  10:42`, no `UTC` labels.

The helpers are `ptv::locale` in `opengl-ui/src/tv/locale_format.hpp`:
`number`, `count` (its forms in `translations_plural.inc`), `time_of_day`,
`day_month`, `updated`, `list_from` and `duration`. Model code passes plain
digits in status codes and `status_text.cpp` formats them; `locale::` is
not allowed below the interface (`tools/layers.txt`).

## Counts

Only two: final search results ("37 results") and progress over 10 s.
Don't: `12,964 titles` header, `All 12,913` chips, `1 / 12,913` position
counters, `48 titles` cards, `Passed 0 / Failed 0 / Total 12913`,
`Channel list updated · N channels` toasts.

## TV basics

**Focus**

- Exactly one visible focus, always: scale 1.05–1.1 plus an outline ≥ 3:1
  against its surroundings, about 4 px at 1080p. [ATV-FOCUS], [WCAG-FOCUS]
- Initial focus on the most likely action (Play on details, first item in a
  grid). [MS-PAD]
- Focus memory: returning to a screen, row or level restores the exact
  focused item and scroll, including after playback deep in a 55,000-item
  list. *(own, from [HIG-FOCUS])*
- Never move focus for the user, except when the focused item disappears
  (then a neighbour). Disabled items don't take focus. [HIG-FOCUS]
  Exception: a button that disables itself when pressed (Refresh, Move up)
  keeps focus until the next arrow, so a second press does nothing
  instead of hitting its neighbour. *(own)*
- Every item reachable by D-pad. Crossing the screen's own controls takes
  ≤ 6 presses (this counts controls, not positions in a list). Grids and long
  lists don't wrap; short vertical menus may. [ATV-NAV], [MS-TV], [XAG-112]
- In RTL, focus moves in the direction pressed on screen, in the mirrored
  layout.

**Large lists**

- L2 / R2 page. A letter or number rail jumps. [MS-PAD], [HIG-LIVE]
- The current letter or group shows where you are; no position counter
  (`1 / 12,913`). *(own)*

**Back (Circle)**

- Order: on-screen keyboard → dialog → engaged control or panel → screen →
  that tab's label in the tab bar → nothing. [FIRE-CTRL] *(order: own)*
- One layer per press; always leaves at once, also while loading. Never loops.
  [ATV-NAV], [XAG-112]
- Never undoes a choice (a chosen chip stays chosen), never switches tab,
  never cancels a download, save or transfer. Only an explicit **Cancel**
  stops work. *(own)*
- A button that jumps to another screen (Go to Sources) counts as a layer:
  Back returns to where it was pressed. *(own)*
- Back from a half-filled form (Add or Edit) leaves at once and keeps a
  draft; no "Discard?" dialog. **Cancel** throws the draft away. *(own)*
- Left and Right never close anything.

**Controller**

| Button | Does |
| --- | --- |
| Cross | Confirm, everywhere [PS5-CROSS] |
| Circle | Back |
| L1 / R1 | Previous / next tab or group |
| L2 / R2 | Page up / down |
| Options | Options for the focused thing (Refresh, Edit, …) |
| Triangle | Search |

Same mapping on every screen. Every shortcut also has an on-screen route.
[MS-PAD], [XAG-112] *(PS5 mapping: own)*

**Text and layout** *(sizes: our reading of the strictest guidelines, Xbox
and Fire TV)*

- Body ≥ 28 px, secondary ≥ 24 px at 1080p; double at 4K. [XAG-101], [FIRE],
  [MS-TV]
- Text contrast 4.5:1, large text and controls 3:1. [XAG-102]
- Safe area 96 × 54 px for text and focusable items; backgrounds and rows may
  bleed. [ATV-LAYOUT], [MS-TV]
- Truncate with `…`; full text in details. [ATV-DRAWER]
- ≤ 6 hints in a hint bar, one hint bar per screen. *(own)*
- Color never carries meaning alone: pair it with words or shape. [XAG-102]

**Motion**

- 100–250 ms (focus 100–150, panels 200–250). [MS-MOTION] *(split: own)*
- Any press cuts an animation to its end. Settings → Reduce motion turns it
  off. ≤ 3 flashes per second. [HIG-MOTION], [WCAG]

## Languages

- Every new string goes through `tr()` in all nine languages: en (keys), es,
  fr, de, it, pt, nl in `opengl-ui/src/tv/translations.inc` (sharing:
  `translations_share.inc`), ar and he in `translations_rtl.inc`. The catalog
  is `opengl-ui/src/tv/i18n.cpp`. Counted phrases (`locale::count`) have
  every plural form in `translations_plural.inc`.
- One whole phrase per key, never fragments
  (not `tr("Expires in ") + N + tr(" seconds")`).
- German runs about 40 % longer than English: leave room, test the longest
  string.
- Arabic and Hebrew mirror the layout; see [RTL_TEXT.md](RTL_TEXT.md).
  Preview with `TV_LANGUAGE_OVERRIDE=8` (Arabic) or `9` (Hebrew)
  `opengl-ui/tools/host-snapshots.sh`.

## Worked examples

1. **Opening during a refresh.** Saved lists show at once. After 1 s the corner
   says "Refreshing" with a spinner; it goes when done. No toast.
2. **Searching while lists load.** One line above the results: "Willow's movies
   aren't in yet". When final: "37 results". Each result names its source.
3. **One source fails.** Corner "Couldn't refresh" until Sources is
   opened; Basalt's row: "Couldn't sign in · List from 27 Dec" with
   **Try again**. A failing channel: "Couldn't play Harbour News" / "Basalt
   didn't respond." / **Try again** / **Back**.
4. **A long save.** No saved movies yet: skeleton grid; after 10 s, in place,
   "Getting movies", a bar, "About 1 minute" only when the size is known.
   Saved movies present: they show; only the corner says "Refreshing".
5. **First launch.** "Add a source to start watching" / **Add source**. The
   first refresh then looks like example 4.
6. **German and Arabic.** Corner: "Wird aktualisiert" · "جارٍ التحديث";
   "Nicht aktualisiert" · "تعذّر التحديث". Corner text is chosen to fit
   360 px; `…` is only a safety net, never the plan.

<!-- Source links -->

[ATL-MSG]: https://atlassian.design/foundations/content/designing-messages/
[ATV]: https://developer.android.com/design/ui/tv/guides/foundations/design-for-tv
[ATV-DRAWER]: https://developer.android.com/design/ui/tv/guides/components/navigation-drawer
[ATV-FOCUS]: https://developer.android.com/design/ui/tv/guides/styles/focus-system
[ATV-LAYOUT]: https://developer.android.com/design/ui/tv/guides/styles/layouts
[ATV-NAV]: https://developer.android.com/design/ui/tv/guides/foundations/navigation-on-tv
[BAYMARD]: https://baymard.com/guidelines/467-indicating-the-number-of-matches-for-filtering-options
[CARBON-EMPTY]: https://carbondesignsystem.com/patterns/empty-states-pattern/
[FIRE]: https://developer.amazon.com/docs/fire-tv/design-and-user-experience-guidelines.html
[FIRE-CTRL]: https://developer.amazon.com/docs/fire-tv/controller-behavior-guidelines.html
[FLUENT-TOAST]: https://fluent2.microsoft.design/components/web/react/core/toast/usage
[GOVUK-ERR]: https://design-system.service.gov.uk/components/error-message/
[HIG-ALERT]: https://developer.apple.com/design/human-interface-guidelines/alerts
[HIG-FOCUS]: https://developer.apple.com/design/human-interface-guidelines/focus-and-selection
[HIG-LIVE]: https://developer.apple.com/design/human-interface-guidelines/live-viewing-apps
[HIG-LOAD]: https://developer.apple.com/design/human-interface-guidelines/loading
[HIG-MOTION]: https://developer.apple.com/design/human-interface-guidelines/motion
[HIG-PROG]: https://developer.apple.com/design/human-interface-guidelines/progress-indicators
[HIG-WRITE]: https://developer.apple.com/design/human-interface-guidelines/writing
[MD1-PROG]: https://m1.material.io/components/progress-activity.html
[MD1-SNACK]: https://m1.material.io/components/snackbars-toasts.html
[MDN-INTL]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Intl/NumberFormat/NumberFormat
[MS-INFOBAR]: https://learn.microsoft.com/en-us/windows/apps/design/controls/infobar
[MS-MOTION]: https://learn.microsoft.com/en-us/windows/apps/design/motion/timing-and-easing
[MS-NUM]: https://learn.microsoft.com/en-us/style-guide/numbers
[MS-PAD]: https://learn.microsoft.com/en-us/windows/apps/design/input/gamepad-and-remote-interactions
[MS-PROG]: https://learn.microsoft.com/en-us/windows/apps/design/controls/progress-controls
[MS-TV]: https://learn.microsoft.com/en-us/windows/apps/design/devices/designing-for-tv
[NNG-EMPTY]: https://www.nngroup.com/articles/empty-state-interface-design/
[NNG-ERR]: https://www.nngroup.com/articles/error-message-guidelines/
[NNG-IVN]: https://www.nngroup.com/articles/indicators-validations-notifications/
[NNG-PI]: https://www.nngroup.com/articles/progress-indicators/
[NNG-RT]: https://www.nngroup.com/articles/response-times-3-important-limits/
[NNG-SK]: https://www.nngroup.com/articles/skeleton-screens/
[NNG-VIS]: https://www.nngroup.com/articles/visibility-system-status/
[PS5-CROSS]: https://www.gamespot.com/articles/sony-makes-a-big-ps5-change-in-japan-swapping-the-circle-and-x-buttons-functions/1100-6482928
[WCAG]: https://www.w3.org/TR/WCAG22/
[WCAG-221]: https://www.w3.org/WAI/WCAG22/Understanding/timing-adjustable.html
[WCAG-413]: https://www.w3.org/WAI/WCAG22/Understanding/status-messages.html
[WCAG-FOCUS]: https://www.w3.org/WAI/WCAG22/Understanding/focus-appearance.html
[WEBDEV-OFF]: https://web.dev/articles/offline-ux-design-guidelines
[XAG-101]: https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/101
[XAG-102]: https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/102
[XAG-112]: https://learn.microsoft.com/en-us/gaming/accessibility/xbox-accessibility-guidelines/112
