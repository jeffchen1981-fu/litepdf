# Two-column continuous strip (#167) — design

Status: designed in chat 2026-12-12. The behaviour decisions (U1–U3) are the user's. Four Fable
consults against `9df2f88` shaped the rest:
- **Consult 1** (the mode fork): chose independent toggles; found the tests that encode today's
  exclusion and the `extent_page_at` / `wants_text_prefetch` gaps.
- **Consult 2** (the default cost of independent toggles): proposed the second preference
  (U1), measured the L1 entry squeeze, and checked reading order through `span_ends`/`join_text`.
- **Consult 3** (architecture): kept the strip's public API page-indexed, no new `LayoutKind`, the
  symmetric spine model, `PageCache` has no capacity setter, and the four-PR order.
- **Consult 4** (a fresh adversarial reviewer, two rounds): found that "both pages of a row are on
  screen" is false once a row is wider than the viewport (memory, current page, search, text), the
  two-set split (`visible()` vs `on_screen()`), the discontiguous-V scheduling defect, the pin
  rule, the two-page text slot and the Two-Page handler's snap. Its L1 probe of `plan_strip_pass`
  was re-run by the author with the same numbers (§4.5).

Spec gate (Full, routine):
- **Opus slot 1** at `722d7db`, fixed in one batch: smoke Row 22 rewritten and the smoke run owns
  `TwoPageContinuous`; navigation pans x to its page (§4.7); extent candidates are rows with an
  on-screen page; a discriminating pan-clamp test; `text_wanted` reset and `pending_text_key` for
  a row; `prefetch_range` stays a range in PR 1 and `ScheduleInput.travel` replaces the inferred
  direction; `DocumentView::two_column()`; the `continuous_menu_state` test; two anchor drifts.
  (The round-1 `pending_text_key` was replaced by the per-page `text_pending_for` in the Codex
  batch.)
- **Codex lens 3** (gpt-6.1-terra@medium, gpt-6.2-sol@high, gpt-5.6-luna@max, sequential) at
  `8f41d2d`, fixed in one batch: per-page text pending (§4.10); top and bottom rules and End
  restricted to on-screen pages (§4.7); PR 1 row-top grouping kept bit-identical (§4.2);
  `switch_layout` carries `columns` from PR 2 (§4.1); the slot emptied when leaving two columns
  (§4.10); previous V a set (§4.5); the scheduling test's cancel oracle; Fit Width with a wider
  neighbouring row stated (§4.3); the extent row tie; an auto-scroll test; "only production
  caller"; U3's cover claim narrowed to the column.
- **Fable consult** at `dd3971d` (user-requested, after the gate), fixed in one batch: per-page
  pending defined by today's `text_wanted` stores (a P0's text included) with a lifetime; the
  carry's horizontal step after `set_desired_pan_x`; a pinned page kept on screen across zoom and
  resize; prefetch tested per page; End pins by vertical overlap; the top rule keeps today's
  `tall` guard; the measurement gate moved to the PR 4 branch and the L1 cap made testable in
  PR 2; the x clamp limited to choosing the page; `travel` filled by today's expression in one
  column.

PR 4 plan gate (Full, routine), 2026-12-28: Opus at `163d862` (the two-column → paged single carry;
arm (c)'s pan; the pass rule's baseline; Row 22's second tab), then Codex lens 3 at `aea128c` (the
measurement arms turn Two-Page on; GPU memory in the pass rule; absolute scroll targets; the menu
sentence in the CHANGELOG; registry values restored unexpanded). Each fixed in one batch.

Issue: #167. Base: `ab2b332` (`origin/main`, Release 1.11.0; `src/` equal to `9df2f88`). Code
anchors are `ab2b332`'s. On `e556a7d` (#263) `DocumentView.cpp` moved: :260/:323/:513 are +1 and
:561/:625/:698/:710/:720 are +30; each PR's plan re-anchors against its own base.
**Amended with the PR 4 plan (2026-12-28, base `6b7edaa`)**; anchors in §4.1, §4.8 and §5.4 are
that commit's. An unsizable page takes its row partner's size (§4.2); the page observer is not
called by a toggle inside the strip (§5.4); the horizontal carry's edge cases (§4.8); the wiring
moves to `ApplyLayout.hpp` (§4.1); the measurement uses US Letter and 3 rows (§5.5).

Related records:
- continuous-scroll spec `docs/superpowers/specs/2026-10-22-continuous-scroll-design.md` (#55: U3,
  §4.2, §4.6, §7.3);
- cross-page selection spec `docs/superpowers/specs/2026-12-01-cross-page-selection-168-design.md`
  (#168: D9, D15, R1);
- text prefetch spec `docs/superpowers/specs/2026-10-10-text-page-prefetch-98-design.md` (#98 §3.5);
- fit modes spec `docs/superpowers/specs/2026-12-07-fit-page-fit-width-254-design.md` (#254 D9, §3.4);
- view rotation spec `docs/superpowers/specs/2026-11-11-view-rotation-53-design.md` (#53);
- memories `project_litepdf_continuous_scroll_55`, `project_litepdf_l1_byte_budget_49`,
  `project_litepdf_background_tab_l1_trim_159`, `project_litepdf_l1_one_slot_163`,
  `project_litepdf_cross_page_selection_168`, `project_litepdf_text_prefetch_98`.

## 1. Problem

Continuous scroll and the two-page spread are mutually exclusive (#55 U3, "this phase"). Turning
the spread on in a strip tab shows the paged spread; choosing Continuous Scroll in a spread tab
turns the spread off. A reader who wants facing pages loses continuous scrolling, and the reverse.

Facts about today's code (checked at `9df2f88`):

- **F1 — the layout table.** `effective_layout` (`src/ui/detail/EffectiveLayout.hpp:18-25`): spread
  wins over the preference. `continuous_toggle` (`:48-51`) forces the spread off in a spread tab.
  Its only production caller is `IDM_VIEW_CONTINUOUS` (`MainWindow.cpp:2093-2113`); tests call
  it at `test_strip_overlay.cpp:162-175`.
- **F2 — state.** The continuous preference is one global HKCU DWORD, `ContinuousScroll`, default
  on (`src/core/ViewPrefs.hpp:14,24`). The spread flag is per tab, in memory
  (`DocumentView::dual_page`). `SessionTab` stores neither (`src/core/SessionState.hpp:20-25`).
- **F3 — the canvas.** Two flags, `impl_->strip` and `impl_->dual_page`; `layout()` is derived,
  strip first (`PdfCanvasStrip.cpp:165-169`). `switch_layout` handles entering or leaving the strip
  and sets the canvas `dual_page` only for `PagedSpread` (`:253`). `apply_effective_layout`
  (`MainWindow.cpp:1085-1105`) calls `switch_layout` only when the strip is involved **and** the
  kind changes; otherwise `set_dual_page`.
- **F4 — strip geometry is one page per vertical position.** `StripLayout`
  (`src/ui/detail/StripLayout.hpp:80-89`) is a prefix sum of page heights with gap
  `kStripGapDip = 8`; `visible()` is a binary search over page tops. Horizontally each page is
  centred, or panned against the widest visible page (`StripScroll.hpp:100-130`,
  `StripViewport.hpp:210-222`).
- **F5 — scheduling takes contiguous page ranges.** `ScheduleInput.visible`, `.prefetch` and
  `.retain` are `StripRange`s (`StripSchedule.hpp:110-122`); `v_count`/`v_bytes` sum the range
  (`:217-222`). L1 is capped at **5 entries** and **1 GiB** per tab
  (`DocumentView.hpp:107`, `#49`); `PageCache` takes the entry cap only in its constructor
  (`PageCache.hpp:55`).
- **F6 — the text slot holds one page.** `DocumentView::text_slot` is the current page's text
  (`DocumentView.cpp:320-323`, `:681-712`); `text_wanted` is one `int`; the strip's fallback text
  request has one `text_flag_` (`StripSchedule.hpp:325-331`) and fires only for
  `v->current_page()` (`PdfCanvasStrip.cpp:572-576`, `:949`). `wants_text_prefetch` is false in a
  spread (`DocumentView.cpp:686-690`).
- **F7 — the paged spread.** Pairs come from `dual_page_compute_left`: page 0 alone, then
  (1,2) (3,4) … (`src/ui/PdfCanvasLayout.hpp`). It shows search hits per slot since #191, refuses
  selection (`PdfCanvas.cpp:1065-1068`) and Select All (`:785-799`).

## 2. Goal and non-goals

**Goal.** With Two-Page Spread on and continuous scrolling chosen for two-page view, a tab shows a
**two-column strip**: the cover page alone in the left column, then (1,2) (3,4) … side by side,
scrolled as one vertical strip, with every text feature the one-column strip has.

**Non-goals.**
- Right-to-left (RTL) pairing. No layout reads `/Direction` or pairs right-to-left today
  (`rg -i "rtl|right.to.left|/Direction" src`); the paged spread has none either. Follow-up issue.
- Any Select All rule of its own: the two-column strip takes the one-column strip's, the whole
  document since #258.
- Persisting Two-Page per tab in the session. The spread flag stays in memory (F2).
- Any change to the one-column strip's behaviour or numbers (§4.2 states the bit-identity claim).
- Any change to the paged spread's behaviour, except that it is no longer the only two-page view.

## 3. Decisions

| # | Decision | Why |
|---|---|---|
| U1 | **Two preferences.** A new persisted `ViewPrefs` value `TwoPageContinuous` (REG_DWORD), **default off**, beside `ContinuousScroll`. The one View > Continuous Scroll menu item reads and writes the preference that matches the tab's mode: `TwoPageContinuous` in a tab whose Two-Page Spread is on, else `ContinuousScroll`. Neither menu item changes the other's state. | User, 2026-12-12. Reaching the paged spread must not require turning continuous scrolling off for single-page tabs too. Default off keeps every user's current two-page behaviour; #55 U3 becomes the default instead of a rule. |
| U2 | **All text features in the two-column strip**: selection (press, drag across pages, auto-scroll), Select All (as in the one-column strip), search highlight, I-beam, #98 text prefetch. | User, 2026-12-12. The one-column strip has them; dropping them would be a regression inside continuous mode. |
| U3 | **Row layout**: top-aligned; a spine between the columns; the cover row and an odd tail put their one page in the **left** column, the right column empty. | User, 2026-12-12. Top alignment keeps every "measured from the page top" contract; the left column matches the paged spread (`dual_page_compute_left` treats page 0 as a left page), so switching between the two two-page views never moves the cover to the other column. (Its exact x may differ: the paged spread centres a page in its slot, the strip puts it against the spine.) |
| D1 | `LayoutKind` keeps three values. `LayoutKind::Strip` means **any** strip; the column count (1 or 2) is a separate canvas state. `effective_layout` returns `{kind, columns}`. | 28 sites compare `layout()` with `LayoutKind::Strip` (`PdfCanvas.cpp` 19, `MainWindow.cpp` 6, `PdfCanvasStrip.cpp` 3); a new kind would silently send the two-column strip down paged branches. |
| D2 | `StripLayout` becomes **row-based internally**; its **public API stays page-indexed**. One column is the identity row map. | Every consumer keys on pages (`std::map<int, PageSlot>`, `bytes_of(page)`, `CarriedPosition.page`, selection, search). |
| D3 | Two page sets: `visible()` = the pages of the rows that intersect the viewport **vertically** (geometry); `on_screen()` = the pages whose **rect** intersects the viewport (scheduling, current page). In one column `on_screen()` is `visible()` by definition (§4.4). | Consult 4: a row wider than the viewport has a page wholly off screen; and feeding the pan clamp from an x-filtered set oscillates (§4.4). |
| D4 | Scheduling takes **page sets**, not ranges. | An x-filtered V is not contiguous ({2,4}); a range would count page 3 and cancel its prefetch (§4.5). |
| D5 | L1 entry cap **10** while a tab shows the two-column strip, **5** otherwise; the byte budget stays 1 GiB. | Consult 2: with 4 pages on screen a cap of 5 leaves one prefetch entry. #49 keeps a count cap beside the byte cap; the bytes bound memory. |
| D6 | Fit events refit to the **current row**: half slot `(cw − 8 DIP)/2`, the pair's max width and height, through a new two-column branch of `PdfCanvas::apply_viewport` that does **not** snap the current page. | #254 D9 makes `apply_viewport` the one fit entry; its paged dual branch snaps to the left page (`PdfCanvas.cpp:346-356`) and is gated on the canvas `dual_page`, false in the strip. |
| D7 | In two columns the current page is the page with the largest **visible area**; a horizontal move that takes the pinned page off screen ends the pin. One column unchanged. | Consult 4: with a row wider than the viewport, the vertical-only rule names an invisible page. |
| D8 | In two columns the text slot holds the **current row** (up to two pages); #98 prefetch and the fallback request cover both. | F6: a press on the row's other page otherwise builds text on the UI thread every time. |
| D9 | No user-visible change ships before the text features: PRs 1–3 are reachable only from the canvas test rig; PR 4 turns the feature on. | #55 precedent (U2 there): the overlays were complete in the PR that exposed the mode. |

## 4. Design

### 4.1 Mode, preferences and the menu (PR 4)

**`ViewPrefs`** (`src/core/ViewPrefs.{hpp,cpp}`): add `TwoPageContinuous` (REG_DWORD, non-zero = on,
missing or wrong type = default **off**), with `two_page_continuous()` /
`set_two_page_continuous()`. `load`/`save` handle both values; a failed write keeps the in-memory
value for the session, as `ContinuousScroll` does (#55 §7.2). Update the header's value table.

**`EffectiveLayout.hpp`**:
```
struct EffectiveLayout { LayoutKind kind; int columns; };   // columns: 1, or 2 only with Strip
EffectiveLayout effective_layout(bool has_view, bool spread, bool pref_continuous,
                                 bool pref_two_page_continuous, bool format_ok);
```
| Condition | Result |
|---|---|
| no view | `{PagedSingle, 1}` |
| spread on, `pref_two_page_continuous` and `format_ok` | `{Strip, 2}` |
| spread on, otherwise | `{PagedSpread, 1}` |
| spread off, `pref_continuous` and `format_ok` | `{Strip, 1}` |
| otherwise | `{PagedSingle, 1}` |

`format_ok` is today's `strip_format_ok` (at least one page and a sized format); a format that
fails it shows the paged spread or paged single, as today.

**Menu.** `continuous_menu_state(has_view, format_ok, spread, pref, pref2)`: enabled as today
(`has_view && format_ok`); **checked** from `spread ? pref2 : pref`. `continuous_toggle` is
deleted. `IDM_VIEW_CONTINUOUS` flips the preference the check reads, saves, and calls
`apply_effective_layout`; it never touches the spread flag. `IDM_VIEW_DUAL_PAGE` is unchanged
except below. The check now matches the screen in a spread tab (today it is checked while the
paged spread shows, `EffectiveLayout.hpp:47-60`). Like `ContinuousScroll` today, a preference
change re-applies the effective layout to the active tab only; a background tab picks it up at its
next tab switch (#55 §7.3).

**`apply_effective_layout`** compares `{kind, columns}`:
- the strip is involved and `{kind, columns}` differs →
  `canvas_->switch_layout(target.kind, target.columns, carry)`, including strip → strip
  (one ↔ two columns);
- otherwise → today's `set_dual_page` path (paged single ↔ paged spread).
It sets the view's L1 entry cap (§4.5) and `v->set_continuous(kind == Strip)` before the switch, on
every call, a tab switch that changes no layout included. The body is `apply_layout` in
`src/ui/detail/ApplyLayout.hpp` (amended with PR 4), so the canvas rig runs what `MainWindow` runs.

**`PdfCanvas::switch_layout(LayoutKind next, int columns, bool carry_position)`** (signature
change in **PR 2**, where the rig is its only two-column caller; PR 4 wires `MainWindow`). It
stores `impl_->strip_columns = (next == Strip ? columns : 1)` beside `impl_->strip`, before the
strip view is rebuilt, and `strip_columns()` exposes it. The existing two-argument callers pass 1
until PR 4.

**`IDM_VIEW_DUAL_PAGE` handler** (`MainWindow.cpp:2086-2106`): the left-page snap
(`change_current_page(left)`) runs only when the effective layout after `apply_effective_layout`
is `PagedSpread`. In a strip the carried page (left or right) is pinned by the carry (§4.8); a snap
there would fire the page observer twice, drop the text slot and record a backward travel. The
rotate handler's left-page `p` (`:2107-2123`) is harmless (the strip kick does not read `p`) and
stays.

**Tab switch** (`MainWindow.cpp:1024`) already calls `apply_effective_layout(incoming, false)`;
a one-column strip tab and a two-column strip tab now switch through `switch_layout`, without a
carry (`carry_position == false`), and the incoming tab's position comes from its `strip_state`
(TabSwitch kick), as today.

**Session restore.** Unchanged: the session stores neither flag, so a restored tab opens with
Two-Page off. `TwoPageContinuous` applies the next time the reader turns Two-Page on.

### 4.2 Row layout (PR 1)

`StripLayout` gains a column count (1 or 2) as a constructor argument; it is the only new input.
Internally:
- **Rows.** One column: row *r* is page *r*. Two columns: row 0 is page 0 alone; row *r* ≥ 1 holds
  pages `2r−1` and `2r` (the second absent for an odd tail), the same pairs as
  `dual_page_compute_left`/`_right`.
- **Row top and height.** `row_top[0] = G`, `row_top[r+1] = row_top[r] + (row_h[r] + G)` —
  the parenthesised sum first, exactly as today's `y += s.h_pt * zoom_ + kStripGapDip`
  (`StripLayout.hpp:86`); `(row_top + row_h) + G` rounds differently in `double`
  (heights 800.1 and 120.2 at zoom 1: 944.3000000000001 against today's 944.3), with
  `row_h[r] = max(h_pt × zoom)` over the row's pages; `total_height` = the last `y`. The
  accumulation order is today's `y += h·zoom + G` (`StripLayout.hpp:83-88`), so one column is
  bit-identical.
- **Public API, page-indexed.** `top(i)` = the top of page *i*'s row (top alignment, U3);
  `height(i)` and `width(i)` = page *i*'s own size (not the row's; `derive_current_page`,
  `visible_by_area`, `carry_from_strip`, `extent_page_at` and `page_at` depend on it);
  `anchor(i) = top(i) − G`. `row_of(i)`, `row_pages(r)`, `row_count()` and `row_height(r)` are new.
- **`visible(y0, y1)`** = from the first page of the first row whose `[top, top + row_h)`
  intersects `[y0, y1)` to the last page of the last such row. Binary search over row tops.
- **`position_at(y)` / `y_of(pos)` / `StripPos`.** Inside a row's band, `InPage{page, fraction}`
  names the row's **tallest** page (ties to the left page) and `fraction = (y − top) / row_h`.
  Between rows, `InGapAfter{page}` names the **last page of the row** above. So the space below a
  short page of a row is still `InPage`, the fraction stays in `[0, 1)`, and a re-layout keeps the
  viewport-top point exactly (#55 §4.5). One column: identical to today.
- `widest(range)` is unchanged.
- **An unsizable page (amended with PR 4).** In two columns a page that cannot be sized is laid out
  at its row partner's size when the partner has one; with neither, both keep page 0's size, as in
  one column. The fit already uses the partner (§4.6), so page 0's size could make the row wider
  than the viewport at Fit Width. The fit does not change: a good page never shrinks for a page that
  shows nothing (#198).

The one-column numbers are bit-identical: every existing test in `test_strip_layout.cpp`,
`test_strip_scroll.cpp`, `test_strip_viewport*.cpp`, `test_strip_carry.cpp` passes unedited (§5.1).

### 4.3 Horizontal model (PR 2)

One column: unchanged (`StripScroll.hpp:100-130`).

Two columns, in content coordinates with the spine at x = 0: a row's left page occupies
`[−G/2 − w_l, −G/2]`, its right page `[G/2, G/2 + w_r]` (G = 8 DIP, the paged spread's gutter
too). The row is symmetric about the spine:
- `H = G/2 + max width over the pages of visible()` (y-only set, D3); `W = 2H`.
- `W ≤ vp_w + kStripFitTolDip` → spine at `vp_w / 2`, pan 0.
- Otherwise `pan_x_eff ∈ [vp_w − W, 0]` and the spine is at `pan_x_eff + H`. This is the shape of
  today's `effective_pan_x` + `page_x` second branch with `widest` replaced by `W`.
- A cover row or odd tail (right column empty) does not move the spine; the reader can pan into
  the empty right half.

`page_rect`, `can_pan`, `pan_x_by`, `effective_pan_x` and `page_at` branch on the column count.
At Fit Width the current row's wider page is `(cw − 8)/2` wide, so `W = cw` within
`kStripFitTolDip` **while no page of another visible row is wider**. A wider page in a neighbouring
row widens `W` and allows a pan, exactly as a wider neighbour does in the one-column strip today:
the fit is of the row current at the fit event (#55 §4.3, #254 §3.4), not of every row on screen.

### 4.4 `visible()` and `on_screen()` (PR 2)

- **`visible()`** (y only, §4.2) feeds everything geometric: `H`, the pan clamp, `page_rect`,
  `can_pan`, `page_at`, painting, `strip_overlay_hits` and the #135 repaint diff.
  (`extent_page_at`'s candidate rows are the rows with a page in `on_screen()`, §4.11.) Feeding the pan clamp from an x-filtered set would oscillate: a wider page
  filtered out shrinks `H`, the clamp pulls the pan back, the page returns, `H` grows (consult 4).
- **`on_screen()`** = the pages whose rect (both axes) intersects `[0, vp_w) × [0, vp_h)`, as a
  sorted page vector. It feeds scheduling (`V`), `visible_by_area`, the current page (§4.7), the
  selection extent (§4.11) and the background trim (`strip_retained_pages`). A short page of a tall row that the viewport has
  scrolled past is not on screen either.
- **Prefetch** `P` = the pages whose **own** rect intersects the band one viewport ahead in the
  travel direction (`[y0 + vp_h, y0 + 2·vp_h)` down, `[y0 − vp_h, y0)` up; today's vertical rule,
  tested per page, not per row) and the horizontal band `[0, vp_w)`, minus `on_screen()`. Per page
  matters: travelling down 500 DIP into a row whose left page is 1600 DIP tall and right page 400,
  the right page lies above the viewport; a per-row test would put it in P and spend a P1 slot on
  a page behind the reader.
- **Retain** = the pages of the rows within one viewport above and below (today's vertical rule)
  whose rect intersects the horizontal band `[−vp_w, 2·vp_w)`: one viewport width of margin on
  each side, as vertically. Panning across the spine does not release a column the reader can
  pan back to at once; at high zoom the far column is beyond the margin and is released, which is
  what halves the memory (§4.5).
- In two columns, `visible_by_area` orders `on_screen()` by visible **area** (vertical × horizontal
  overlap), ties to the lower index, the current page first when it is on screen.
- **In one column, `on_screen()` is defined as `visible()`**, and `P`, retain and
  `visible_by_area` are today's, with no horizontal test. It is not merely equal by geometry: a
  one-column page narrower than the widest visible page but wider than the viewport can sit wholly
  outside `[0, vp_w)` at an extreme pan (its right edge is at least `vp_w − (widest − w)/2`, which
  is negative once `widest − w > 2·vp_w`). Applying the rect test there would change today's
  scheduling; this design does not.

### 4.5 Scheduling and L1 (PR 1 types, PR 2 behaviour)

**Types (PR 1, behaviour-neutral).** Only `ScheduleInput` changes: `.visible`, `.prefetch` and
`.retain` become sorted page vectors (`StripPageSet`, with `contains(page)`), and a new
`ScheduleInput.travel` (`StripTravel`) replaces the inference `upward = p.last < v.first`
(`StripSchedule.hpp:225`), which a set-valued P cannot support (a row straddling the viewport top
can put its short page in P and its tall page in V). One column fills `travel` with today's
expression on the ranges (`p.last < v.first`), so it is identical by construction, including the
corner where V is empty; two columns fill it from the viewport's travel. The tests' `input(v, p)`
helper does the same, so `test_strip_schedule.cpp:475` ("travelling up …") stays unedited. `plan_strip_pass` sums
`v_count`/`v_bytes` over the set; the previous V becomes a set too
(`ScheduleInput.previous_visible` replaces `previous_first_visible`/`previous_last_visible`,
`StripSchedule.hpp:120-121`; `PageBitmapSet::previous_visible` (`PdfCanvasImpl.hpp:51`) follows,
with its reads at `PdfCanvasStrip.cpp:700-701`, its write at `:705` and its reset in
`PageBitmapSet::clear()` at `:157`), so `strip_detail::same_visible`
compares two sets and `{2,4}` → `{2,3,4}` sets `visible_changed` (a range pair would call them
equal and skip `cancel_thumbnails`, `:292`); P1's "nearest first"
walks P in travel order (ascending page for Down, descending for Up), which is today's order.
`prefetch_range`, `StripViewport::prefetch()`, `visible()` and `retain()` **keep returning
`StripRange`** in PR 1; `strip_reschedule` converts them with one `to_set(StripRange)` helper when
it fills `ScheduleInput`. So `test_strip_viewport.cpp:44-46`, `:122-124` and
`test_strip_schedule.cpp:397-406` (assertions on `prefetch_range`'s range) stay unedited; only the
tests that build a `ScheduleInput` change how they build it (through `to_set`), never an expected
value. PR 1 states this signature change.

**Behaviour (PR 2).** In two columns V = `on_screen()`, and P and retain are §4.4's sets, built by
new set-valued functions beside the one-column ones (which stay). The plan's order is unchanged:
sweep, release (outside retain), fail_reset, cancel, P0 by `visible_by_area`, P1 nearest first in
travel order.

**L1 entry cap (D5).** New `PageCache::set_l1_capacity(n)` (takes the cache lock; when shrinking,
evicts from the LRU tail until `size ≤ n`) and `DocumentView::set_l1_capacity(n)`;
`apply_effective_layout` sets `l1_capacity_for(target)`: 10 for `{Strip, 2}`, 5 otherwise, on
every call (a tab switch between two one-column strip tabs runs no `switch_layout`, and the
incoming tab's view may still hold 10). The background trim already
reads `v.l1_capacity()` (`MainWindow.cpp:976`), so a background two-column tab keeps up to 10
shown pages; the #159 pin rule is unchanged. The byte budget is untouched.

**What this buys, and what it does not** (`plan_strip_pass` probe at `9df2f88`, cap 10, budget
1 GiB, A4 page bytes from #163's 489 MiB at 800 % on a 200 % display, scaled by zoom²; P = the next
row's two pages):

| Zoom (200 % display) | Page | V = one row: P1 sent | V = two rows: P1 sent |
|---|---|---|---|
| 800 % | 489 MiB | 0 / 2 | 0 / 2 |
| 600 % | 275 MiB | 1 / 2 | 0 / 2 |
| 500 % | 191 MiB | 2 / 2 | 1 / 2 |
| 400 % | 122 MiB | 2 / 2 | 2 / 2 |

The table is the case where **both columns are on screen** (the reader is near the spine). Away
from the spine at high zoom, one column is off screen and outside retain, so V and memory match
the one-column strip. Near the spine at 600 % and above, prefetch is starved and each row scrolled
into renders cold, and the row-straddle step holds about twice the one-column D2D commit
(4 pages on screen). This is a residual to measure and put to the user (§6, §5.5 on the PR 4 branch).

### 4.6 Fit (PR 2)

`PdfCanvas::apply_viewport` gets a two-column-strip branch, ahead of the `!dual_page` test:
`set_viewport(slot_px, ch_px, dpi, pair)` with `slot_px = (cw − 8 DIP)/2` and `pair` = the other
page of the current page's row (none for the cover row or an odd tail, which fit like a pair of
one: the cover takes half the width). No snap to the left page: `DocumentView::set_viewport` already
takes the max of the current page and `pair_page` (`DocumentView.cpp:432-445`), so either page of
the row gives the same zoom. Only fit events refit (`DocumentView.cpp:327`, #254 §3.4) — unchanged.

### 4.7 Current page (PR 2)

One column: unchanged.

Two columns, `derive_current_page` gains a column-aware variant:
- **Bottom rule.** Scrolled to the end (`total − vp_h ≥ 1` and `scroll_y ≥ max − 0.5`): the page of
  the **last row that is in `on_screen()`** with the largest visible area; if no page of the last
  row is on screen, the area rule below.
- **Top rule.** `total − vp_h ≥ 1` (as today's, `StripScroll.hpp:47-49`; a strip that fits has no
  top rule), `scroll_y ≤ 0.5` **and page 0 in `on_screen()`**: page 0 (the cover row has one
  page). With the cover panned off screen (a tall viewport showing row 1's right page beside an
  empty right half), the area rule below.
- **Otherwise**: the page of `on_screen()` with the largest visible **area** (vertical overlap ×
  horizontal overlap), ties within `kStripTieDip` to the lower index. An equal-height row with both
  columns fully visible names its left page.
- **`on_screen()` empty** (only gaps, the spine or an empty right column on screen):
  `position_at(y0)`'s page, as today's "only gaps" rule.

**Pin.** The navigation pin still ends at the next vertical scroll input. In two columns, a
horizontal input (Shift or tilt wheel, ←/→, horizontal drag) that leaves the pinned page outside
`on_screen()` also ends it; a horizontal input that keeps it on screen keeps the pin. This amends
#55 §4.6 ("it cannot change which page is on screen"), whose premise does not hold in two columns.
Crossing the spine changes the current page once per crossing: one observer call, no text drop
(§4.10). A zoom relayout (`relayout`, `StripViewport.hpp:78-86`) or a viewport resize
(`set_viewport`, `:89-93`) is neither input; in two columns, after either, a pinned page outside
`on_screen()` gets the horizontal step below (`bring_page_on_screen_x`) if its rect still meets
`[0, vp_h)`; if it does not (vertically gone after a resize), the pin ends and the pan is kept, since
panning to an unreachable page can slide the pages still in view off screen. A zero-size viewport
(a minimised window) changes neither.

**Navigation brings its page on screen horizontally.** In two columns every path that pins a page
also pans x so that page is on screen: `StripViewport::navigate` (Ctrl+G, the page box,
thumbnails, the outline, `navigate_click`, `strip_navigate`), `pin_at` (Home; End, which in two
columns pins not `page_count − 1` but the last row's page with the **largest vertical overlap**
with the viewport after the vertical move, ties to the higher index — x is not consulted, since
the pan follows from the choice. An equal-height last row gives the last page, as today; a short
last right page lying wholly above the viewport gives the left page), `strip_kick`'s
build-time `navigate(current_page)`, and every carry into the strip from a paged layout. For the
carry the horizontal step is a separate `StripViewport::bring_page_on_screen_x(page)` that
`switch_layout` calls **after** `set_desired_pan_x(pan)` (`PdfCanvasStrip.cpp:460-461`): inside
`apply_carry` it would be overwritten by that line, whose `pan` is 0 from a spread
(`:364`, `:385-417`). The rule, applied after the vertical move: if the
page's rect lies wholly inside `[0, vp_w)` at the current pan, keep the pan; else if the page is
no wider than the viewport, the smallest pan change that puts it wholly on screen; else put the
page's **left edge** at x = 0 (the start of its lines). Then the clamp. A right-column page is
otherwise left wholly off screen by a fresh build's pan 0 whenever `W > vp_w`, and the status bar,
Select All and Copy would name an invisible page (slot-1 finding 2). The strip → strip carry
(§4.8) and search (§4.9) keep their own horizontal rules.

**How the view knows it is in two columns.** `DocumentView::two_column()` = `dual_page &&
continuous`, both set by `apply_effective_layout` (PR 4) and by the rig helper (PRs 2–3). It
gates `wants_text_prefetch`, the row-wide text slot (§4.10) and nothing else in core.

### 4.8 Strip → strip carry (PR 4)

A Two-Page toggle inside the strip (one ↔ two columns) goes through `switch_layout`:
- **Vertical.** The existing `CarriedPosition {page, offset_dip}` from `sv.carry()`: the current
  page (derived or pinned) and `scroll_y − top(page)`, scaled by the fit ratio as
  `apply_layout_carry` already does. `apply_carry` navigates to the page and pins it
  (`StripViewport.hpp:280-286`), so a right page carried into two columns stays current, and a
  round trip without scrolling returns to it.
- **Horizontal.** The carried page's left edge keeps its screen x, then the new model's clamp. In
  one column a page that fits the viewport is centred whatever the pan, so the pan becomes 0. In two
  columns a carried page that the clamp leaves off screen is panned back on, as any pinned page is
  (§4.7).
- **Thumb drag.** `switch_layout` clears `thumb_drag_live` and `thumb_drag_dead` only when entering
  the strip from a paged layout. Strip → strip keeps both as they were, so `strip_kick`'s relayout
  (`PdfCanvasStrip.cpp:543`) ends a live drag, and a dead flag set by `set_view` on a tab switch
  survives (consult 4, F5). Today's code (`:235-247`) clears them on every entry into the strip.
- `strip_view.reset()` and `strip_set.clear()` run for strip → strip as for any switch (the scale
  usually changes).

Two columns → paged single (amended with PR 4): the page's own left-edge x is carried and clamped;
the two-column pan places the spine, not the page. Otherwise strip ↔ paged spread and strip ↔ paged
single keep today's carries (`StripCarry.hpp`,
#197/#210/#217/#218 rulings). A two-column strip's carry **out** to the paged spread takes the
carried page as the spread's held page, as the one-column strip's does.

### 4.9 Search (PR 2)

- **Highlight.** `strip_overlay_hits(visible(), …)` and `strip_paint` already paint per page under
  each page's draw affine; with `page_rect` right, hits land right.
- **Hit into view.** `StripViewport::scroll_hit_into_view` in two columns first scrolls y as today
  (24 DIP margin, else centre), **then** pans x so the hit's quad is horizontally on screen with the
  same margin (else centred horizontally), then the clamp. y first because `H` follows the rows
  in `visible()`. It needs the hit's left and right edges in view space under rotation: new
  `hit_left_pt` / `hit_right_pt` beside `hit_top_pt` / `hit_bottom_pt` (`src/ui/detail/PageAnchor.hpp:110-118`).
  Both callers get it: `scroll_into_view`'s strip branch (`PdfCanvas.cpp:519-532`) and
  `switch_layout`'s `landing_hit` (`PdfCanvasStrip.cpp:280`).
- **Search start page.** `find_start_page`'s strip branch (`MainWindow.cpp:2616-2619`) uses
  `visible().first`, the first row's first page — on screen or one column away; kept.
  `CrossTabSearch.cpp:177` starts a background tab's scan from the current page's pair left — kept.

### 4.10 Text slot (PR 3)

The #98 slot becomes **row-wide in two columns** (one page otherwise). Five changes:
1. `text_slot` holds up to two `TextPage`s; `has_text_for(p)`, `offer_text` and `text_for` accept any
   page of the **current row** (in one column, the current page — unchanged).
2. `set_current_page` empties the slot only when the current **row** changes, so crossing the spine
   does not drop the text.
3. `text_wanted` stores the row's key (its first page); `RenderRequest` gains `text_key` (default
   `page_num`) and the worker's rule 2 compares `text_wanted` with `text_key`
   (`RenderEngine.cpp:170-172`). `offer_text` and `text_for` reset `text_wanted` to −1 only when
   the slot then holds **every** page of the row (`DocumentView.cpp:698`, `:710` reset it after
   one page today); otherwise the left page's landing would make the right page's in-flight build
   fail rule 2 and be dropped. `text_wanted` is the worker's gate only. **Whether a page's text is
   pending is per page in two columns**: `pending_text_page()` becomes `text_pending_for(page)`.
   **In one column it is exactly today's `text_wanted == page`** and the set below is not used:
   today's text P0 goes to `visible_by_area.front()`, which can differ from the current page (the
   pin, the top and bottom rules), so a set kept in one column would still hold a page that
   today's code already treats as not pending. One column therefore keeps today's residual too: a
   text the worker skipped (rule 3) stays pending until the page changes, and a press then builds
   it synchronously (#98 §3.4).
   In two columns it is backed by a per-view set `text_pending`, read and written on the UI thread
   only (the worker reads `text_wanted` alone). Every two-column store is a current-row page
   (item 4 and the fallback request only current-row pages, and the view refuses the text part of a
   request for any other page), so the set holds at most the row's pages. A page **enters** it wherever today's code stores `text_wanted = page` — both submit
   paths that attach `on_text` (`DocumentView.cpp:561`, `:625`) — so a text carried by a P0 is
   pending. In two columns only
   `request_page_render` carries text and sets `text_key` to the row key; the paged
   `request_render_with_prefetch`, which has no drop callback, submits without it. Each text submission
   takes the next value of a per-view serial; the set records, per page, the serial that entered
   it, and `RenderRequest` carries it as `text_serial`. A page **leaves** when `offer_text`/
   `text_for` takes that page's text, or when the worker ends that submission without a text:
   `RenderRequest` gains `on_text_dropped(serial)`, called once when a request carrying `on_text`
   is **skipped** — a cancel checkpoint, or skip rules 2–4 before or after the build — and posted
   to the UI thread like `on_text`. The engine stopping (rule 1) calls nothing. **A failure is not
   a skip** (amended 2026-12-23): a failed render, a gate refusal and a build that yields no text
   call nothing, and the page stays pending until its row changes, as in one column. The handler
   below asks again at once, so a drop for a page whose text never builds would rebuild it at
   message speed for as long as its row is current. Only two-column requests carry the callback. A drop whose serial is not the page's current one changes nothing (a replaced
   request's late drop). The UI handler, after removing the page, runs the fallback for it at once
   (the completion hook's `request_text` call, `PdfCanvasStrip.cpp:953`), because the drop
   arrives after that hook already saw the page pending (`on_complete` runs before
   `maybe_deliver_text`, `RenderEngine.cpp:534-538`) and no later input may come. Without the
   drop, rule 3 — the left page's build skipped while the right page's P0 is still queued — would
   leave the page pending until the row changes, the fallback would never request it, and a press
   would build it synchronously. In one column `on_text_dropped` changes nothing. The whole set is
   **cleared** wherever `text_wanted` becomes −1 for a reason other than a completed row (`:260`,
   `:323`, `:513`, the row change of item 2, leaving two columns below). Its two readers
   (`PdfCanvasStrip.cpp:575`, `:953`) ask it for their own page. A row key cannot serve: with
   page 1's text pending it would report page 2 pending too.
4. `SchedulePlan::text_on_p0` becomes, in two columns, the set of current-row pages in P0 (one
   column: today's `visible_by_area.front()` when it is in P0); the completion hook
   (`PdfCanvasStrip.cpp:949`) fires for any page of the current row; `strip_after_change`'s fallback
   requests text for each current-row page missing from the slot.
5. `StripRenderState::text_flag_` becomes one flag per page. `request_text` cancels the flags of
   pages **outside the current row** and the page's own previous flag (one column: every earlier
   flag, today's behaviour, so `test_strip_schedule.cpp:379`'s "page 5's request cancels page 4's"
   stays unedited). In two columns the pages outside the row are cancelled even when the call submits
   nothing (a page not yet in L1), so a cold row does not leave the last row's requests queued
   (amended 2026-12-28). `test_text_prefetch_view.cpp:231-251` asserts `pending_text_page()`; PR 3
   rewrites it to `text_pending_for` with the same expected values, and adds the one-column case
   that case never reaches (two text submissions without a page change, §5.3).

**Leaving two columns.** Any change of `two_column()` (Two-Page off or on inside the strip, the
strip left or entered) empties the slot and sets `text_wanted` to −1, whether or not the current
row changes, so a one-column view never holds a second page's text or a row-keyed request. The
current page's text is requested again by the next pass (one build). Today `set_dual_page(true)`
already drops a wanted build (`DocumentView.cpp:511-513`); `false` does not. Set again while
`two_column()` is already true, it drops nothing. In the app, turning
Two-Page on in a strip tab sets the spread flag before `apply_effective_layout` clears
`continuous`, so `two_column()` is true between the two calls and the slot empties: one text
rebuild on the way back from the paged spread, accepted.

**A new view epoch** (2026-12-23). `set_view` and `switch_layout` bump the canvas's epoch, so the
texts and drops still queued are ignored and nothing would take their pages out of `text_pending`.
In two columns both therefore clear the set and set `text_wanted` to −1 on the view they show; the
slot is kept. One column is unchanged.

`wants_text_prefetch` becomes `(!dual_page || two_column()) && !has_text_for(page)` (the paged
spread keeps today's false). The #98 rules "a handle in the slot is never replaced", "P0 is never cancelled" and "no text
from L2" hold. This amends #98 §3.5 ("memory stays bounded to one page per tab": two pages in a
two-column strip tab). #129 (tab-switch cancel of P1 text) and #130 (search on its own document)
are unaffected.

### 4.11 Selection (PR 3)

- **Press.** `page_at` with the two-column `page_rect`; a press in the spine, beside a short page or
  in the empty right column of a cover row or odd tail is a gap press (#168 R5: no selection starts,
  Chars mode clears it).
- **Extent (amends #168 D9).** In two columns, **for choosing the page only**, the pointer is
  clamped to the viewport in **both** axes, `[0, vp_w] × [0, vp_h]`; the point inside the chosen
  page stays raw in x as today (`PdfCanvas.cpp:985-990`, #168 §2). One column is unchanged. It maps to the **nearest row** by vertical distance among the rows
  that have **at least one page in `on_screen()`** (a pointer equidistant from two such rows takes
  the lower row index, as today's page tie), then to the page of that row **nearest by x** among
  its pages in `on_screen()`, ties to the lower index. A pointer in the spine or an empty
  right column maps to the row's nearest on-screen page. With `on_screen()` empty there is no
  candidate: `extent_page_at` returns `nullopt` and the extent stays, as today's empty-V case
  (`StripViewport.hpp:241-243`). A row of `visible()` with no on-screen page (its tall page panned
  off, its short page scrolled past) is never a candidate, so the extent never lands on a page
  the reader cannot see (#168 D9's "pages on screen" rule).
- **Order.** Unchanged: `span_ends` orders by page index and `join_text` joins in ascending page
  order (`SelectionRange.cpp:17`, `:43`); (1,2)(3,4) in index order is left-to-right reading order.
  A drag down the left column from row 1 to row 3 selects all of pages 2–4 between the ends: page
  order, as Copy expects (§6).
- **I-beam.** `update_cursor` uses `page_at` (strip branch already); arrow over the spine and the
  empty column.
- **Select All.** The strip's rule since #258 (#263, #265): the whole document, with the current page
  (§4.7) built at once. (Written as "the current page" before #258; amended 2026-12-23.)
- **Auto-scroll.** Vertical only, unchanged (#168 D12).

### 4.12 Rotation

The layout consumes rotated page sizes (`DocumentView::page_sizes()`), so a row's height and
widths are the turned pages'. Pairing does not change with rotation; each page is drawn under its
own `draw_affine` in its rect. `PdfCanvas::rotate`'s strip branch already resets the strip view and
the Rotate kick refits (D6).

## 5. Testing

### 5.1 PR 1 — row model and set types (behaviour-neutral)

- **Regression oracle:** every existing strip test passes **unedited in its expected values**:
  `test_strip_layout.cpp`, `test_strip_scroll.cpp`, `test_strip_viewport*.cpp`,
  `test_strip_carry.cpp`, `test_strip_overlay.cpp`, `test_strip_fit_tolerance.cpp`,
  `test_document_view_strip.cpp`, and the canvas rig suites. `test_strip_schedule*.cpp` change only
  how they build the input.
- **New `test_strip_layout_rows.cpp`:** two-column rows for `strip-unequal`-shaped sizes: row tops
  and totals; `top(i)` of both pages of a row equal; `height(i)` the page's own; `visible()` keeps
  the taller left page when the right page is short (left 800, right 400, `visible(500, 600)`
  contains the left page); `position_at`/`y_of` round trip inside the short page's empty space
  (`fraction < 1`) and in the gap between rows; cover row and odd tail have one page.
- **Probe for bit-identity:** a test that builds one-column layouts from the existing fixtures'
  sizes through both the old formula (inline) and the new class and compares every `top`/`total`
  with `==`.

### 5.2 PR 2 — two-column geometry and scheduling (rig only)

Pure headers:
- Horizontal model: spine at `vp_w/2` when `W` fits; pan range `[vp_w − W, 0]`; spine x at both
  ends; Fit Width `W = cw` within `kStripFitTolDip`; a cover row does not move the spine.
- `on_screen()`: a page whose column is wholly left or right of the viewport is excluded; a short
  page scrolled past is excluded; in one column `on_screen()` returns `visible()`'s pages even for
  a page panned wholly off screen (widest 5·vp_w, the page 1.1·vp_w, pan at the left end).
- Pan clamp from `visible()`, not `on_screen()`: row 1 = left page 2·vp_w wide, right 1·vp_w;
  after `pan_x_by(-1e9)` the left page is wholly off screen, and `pan_x_eff()` must equal
  `vp_w − W` with `W = 2·(G/2 + 2·vp_w)` (the off-screen left page's width). A clamp fed from
  `on_screen()` gives `W = 2·(G/2 + vp_w)` and fails it.
- Top and bottom rules see only on-screen pages: cover and row 1 both wider than the viewport,
  viewport tall enough to show the cover and row 1's top, `scroll_y = 0`, pan at the right end
  (page 0 not in `on_screen()`, page 2 in it) → current page 2, not 0. Last row = (left 1600 DIP
  tall, right 400), `vp_h` 300: End pins the left page (the right one lies above the viewport),
  and the pinned page is in `on_screen()`. Overlap, not area: rows above, last row = (left 280
  tall, `0.2·vp_w` wide; right 200 tall, `0.75·vp_w` wide), `vp_h` 300: End pins the left page (an
  area rule picks the right).
- `PdfCanvas::switch_layout(Strip, 2, …)` from the rig leaves `strip_columns() == 2` before the
  first `strip_kick`, and a right-column page's `page_rect` is the two-column one.
- Carry from a paged spread at Custom 200 % with held page 2 (`W > vp_w`) into two columns:
  page 2 is current, pinned and in `on_screen()`.
- Prefetch per page: geometry of the §4.4 example, travel Down → page 2 not in P.
- Navigation pans x: two columns, both pages of row 1 `0.95·vp_w` wide (`W > vp_w`), pan 0;
  `navigate(2)` leaves 2 in `on_screen()` and its rect wholly inside `[0, vp_w)`; a page wider
  than the viewport lands with its left edge at x = 0. End: last row of equal heights → pins the
  last (right) page and pans it wholly on screen; last row (left 1600, right 400), `vp_h` 300 →
  pins the left page. A zoom ×4 after `navigate(2)` from Fit Width, and a resize narrowing the
  viewport, leave the pinned page 2 in `on_screen()`. End with a last row 200 tall at `vp_h` 600,
  then a resize to `vp_h` 300 (the top point kept, the last row now below the viewport): the pin
  ends.
- Current page: area rule; equal-height row → left; pan to the right column → right; bottom rule
  with only the last row's left column on screen → that left page; pin ends when a horizontal pan
  takes the pinned page off screen, kept when it stays on.
- Scheduling: V = {2,4} (right column only) does not count page 3 in `v_count`/`v_bytes`, and
  never cancels page 3's Pending P1 **as promoted**. Its fate follows today's rule
  (`StripSchedule.hpp:183-196`): outside retain → in `release` (which cancels it); inside retain
  but outside V and P → in `cancel`, not in `release`; inside P → neither. Retain keeps the far
  column within one viewport width, releases it beyond; the §4.5 table as expected values
  (`plan_strip_pass` with cap 10); with `travel = Up` and a P that holds the short page of the row
  straddling the viewport top, P1 order is descending page order; previous V `{2,4}`, current V
  `{2,3,4}` → `visible_changed` (and `cancel_thumbnails` called once).
- Fit Width with a wider neighbour: cover 500 pt wide, row 1 pages 1000 pt, viewport 1000×300 DIP,
  fit on the cover row → cover at `(cw − 8)/2`; `W` follows `visible()` and exceeds `cw` while
  row 1 is on screen (the stated rule, not a tolerance failure).
- `PageCache::set_l1_capacity`: shrink evicts from the LRU tail to `n`; grow admits more; zero
  caches nothing.
- `scroll_hit_into_view`: a hit in the off-screen column ends with its quad horizontally on screen;
  rotated 90° uses the turned edges.

Canvas rig (`CanvasRig.hpp`, new `enter_two_column_strip` helper):
- Fit: Fit Width and Fit Page from the cover row and from a pair (`spread-unequal.pdf`) give the
  half-slot zoom; the current page is not snapped.
- Paint: both pages of a row painted at their rects; the cover row's right column empty.
- L1: `l1_capacity_for(EffectiveLayout)` (a pure function in `EffectiveLayout.hpp`, PR 2; 10 for
  `{Strip, 2}`, 5 otherwise) and `DocumentView::set_l1_capacity`'s effect on the cache. PR 4's
  `apply_effective_layout` calls it; its tab-switch case is tested there (§5.4).

### 5.3 PR 3 — text features (rig only)

- Press on the right page of a row after both P0 completed: `sync_text_builds` unchanged (D8).
- Deterministic order (no timing): in a two-column view request text for pages 1 and 2 of row 1;
  `offer_text` page 1's text first; `text_wanted` still holds the row key (not −1), and page 2's
  request still passes rule 2; after page 2's `offer_text`, `text_wanted` is −1 and both pages
  answer `has_text_for`.
- `text_pending_for(page)`: with page 2's text in flight, the fallback request for page 2 is not
  submitted again; with page 1's text in flight and page 2's missing (its request ended with
  `on_text_dropped` under rule 3), the fallback **does** submit page 2, and a press on page 1
  after both texts landed leaves `sync_text_builds` unchanged.
- Rule 3 drop (deterministic, engine with one worker or the view driven directly): page 2's
  request ends with `on_text_dropped`; `text_pending_for(2)` is false and page 2's text is
  submitted by the drop handler itself, with no further input or pass. A late drop naming a
  replaced serial leaves the newer entry pending. A cancelled render of a request carrying
  `on_text` calls `on_text_dropped` once (engine test); a failed render and the engine stopping
  call it never.
- A tab switch and back with both texts still queued: neither page is pending, and both land.
- A build that yields no text calls `on_text_dropped` never; a cancel past the gate calls it once.
- Set cleared: page 2 entered (submitted with `on_text`, never offered), then the row changes:
  `text_pending_for(2)` is false. Entered again, then Two-Page off inside the strip: false.
- One column unchanged: text submissions for page A then page B with no page change give
  `text_pending_for(A)` false and `text_pending_for(B)` true (today's `pending_text_page() == B`);
  a drop for B leaves B pending.
- Leaving two columns: with both texts of a row in the slot, Two-Page off inside the strip (same
  row) empties the slot and sets `text_wanted` −1; a late page-2 text completion is not offered;
  the next pass requests the current page's text once.
- Crossing the spine by pan does not empty the slot; changing row does.
- Worker rule 2 with `text_key`: a request for either page of the current row is still wanted.
- Drag: extent maps by row then by x; pointer at x = −500 with the left column off screen does
  not pick the left page; a drag from row 1 left down to row 3 left selects pages 2, 3, 4 and
  Copy joins them in page order; row 1 = (left 1600 DIP tall, right 400), widths vp_w, pan at the
  right end, `scroll_y = top(1) + 500`: `extent_page_at(vp_w/2, 0)` returns a page of
  `on_screen()` (never page 1 or 2), and with `on_screen()` empty it returns `nullopt`.
- Extent row tie: a pointer exactly midway in the gap between two eligible rows picks the lower
  row.
- Auto-scroll: a drag from row 1's right page held below the viewport advances `scroll_y` on the
  auto-scroll clock (#168 PR 3's stepper, vertical only) and the extent re-maps each tick to a page
  of `on_screen()` in a lower row.
- Press in the spine and in the cover row's empty column is a gap press.
- Search highlight paints on a right-column page.

### 5.4 PR 4 — mode, menu, carry

- `test_effective_layout.cpp`: the five-row table of §4.1, including `{PagedSpread, 1}` when the
  format fails and `{Strip, 2}` only with both spread and `pref2`. The old "spread wins" case
  (`:29`) is rewritten to the new table.
- `test_strip_overlay.cpp:147-158` (`continuous_menu_state`, three arguments today): rewritten for
  the five-argument form (checked from `pref2` in a spread tab, from `pref` otherwise; enable
  unchanged). `:162-175` (`continuous_toggle`): deleted with the function.
- Tab switch: a two-column tab's view at cap 10; switch to a one-column strip tab after
  `TwoPageContinuous` was turned off on another tab → the incoming view's cap is 5.
- `test_view_prefs.cpp`: `TwoPageContinuous` default off; round trip; wrong type keeps default;
  `ContinuousScroll` unaffected.
- Rig: strip → strip carry both ways keeps the page and in-page offset (scaled); a right page
  carried into two columns stays current and pinned; a round trip without scrolling returns to the
  same page; a thumb drag live across a strip → strip tab switch ignores its queued track messages;
  the Two-Page handler does not snap in a strip (the page observer is not called: the carried page is
  already current).
- Smoke (`scripts/smoke-test.ps1`, run locally through the wrapper per
  `reference_litepdf_smoke_script_rules`):
  - **Row 22 is rewritten** (`smoke-test.ps1:1921-1940` asserts today's rule: from a two-page tab,
    40066 turns the spread off and 40062 reads unchecked). New Row 22: from a two-page tab
    (`TwoPageContinuous` 0, the paged spread, no scroll bar), 40066 keeps the spread on, turns
    `TwoPageContinuous` to 1 and shows the two-column strip (scroll bar on); 40062 and 40066 both
    read checked; `ContinuousScroll` stays 1. Then 40066 again returns to the paged spread
    (`TwoPageContinuous` 0, 40066 unchecked, 40062 checked) while a second single-page tab stays
    in the strip.
  - **The smoke run owns `TwoPageContinuous`** as it owns `ContinuousScroll`: captured before the
    first launch, set to its default (the value removed) by `Set-SmokeDefaultPref`
    (`smoke-test.ps1:124`, called at `:172` and `:2571`) before every row that does not set it, restored at the end and from the
    trap (#55 PR 4 latch). With that default, Row 43 (`:2427`, 40062 on, expects the paged
    spread's half-slot fit) is untouched.

### 5.5 Measurement gate (on the PR 4 branch, before it merges)

Local, at 800 % on the 200 % display, `large.pdf` (US Letter): the #55 memory gate's per-step private bytes
and GPU process memory for (a) the one-column strip, (b) two columns with the reader away from the
spine, (c) two columns at the spine, scrolling by PgDn through 3 rows, two runs per arm. It runs on the PR 4 build, the
first in which the app reaches two columns (PRs 1–3 reach them only from the rig, D9). The result
goes to the user before PR 4 merges (the §4.5 residual). (b) must be within noise of (a), in both.

**Measured 2026-12-29** on the build of `e4b8d4a`, NVIDIA GeForce RTX 3060 Ti (8 GiB dedicated),
192 dpi, canvas 1540 x 982 px (770 DIP wide), runs in the order a, b, c, a, b, c. Each run recorded
43 PgDn steps, from pos 12972 to 31974 (the page or row at index 2 to that at index 5), each read
once the process was idle. The largest reading of each run, in MiB:

| Arm | Private bytes, run 1 / 2 | GPU process memory (dedicated + shared), run 1 / 2 | CPU per step, median / largest (ms), both runs |
|---|---|---|---|
| (a) one column | 2101.9 / 2142.6 | 1109.1 / 1150.9 | 0 / 453 |
| (b) two columns, only the left one on screen | 2096.0 / 2128.4 | 1104.5 / 1137.0 | 0 / 562 |
| (c) two columns, both on screen | 3078.8 / 3133.1 | 2083.7 / 2139.4 | 0 / 859 |

The rule for (b), fixed before the first run: its larger run at most A + max(5 % of A, the
difference between the two (a) runs), A being the larger (a) run. **(b) passes both:** 2128.4 against
2249.7, and 1137.0 against 1208.4. **(c)**, which has no pass mark, takes about 1.0 GiB more than
(a): 1.46 times the private bytes and 1.86 times the GPU memory. That is the §6 residual, for the
user to accept or not before the merge.

### 5.6 Mutation

Per PR, hand mutants that the new tests must kill: the identity map's accumulation order (PR 1);
`on_screen()` replaced by `visible()` in scheduling (PR 2); the pan clamp fed from `on_screen()`
instead of `visible()` (PR 2); `navigate` without its horizontal pan (PR 2); the pin kept on a
horizontal pan that hides the page (PR 2); the slot cleared on a spine crossing (PR 3);
`text_wanted` reset after the first page of the row (PR 3); the extent candidate rows taken from
`visible()` instead of rows with an on-screen page (PR 3); the pending check keyed by row instead
of page (PR 3); `on_text_dropped` ignored, or its handler not running the fallback (PR 3); End by
area instead of vertical overlap (PR 2); the pin kept after a resize leaves it vertically outside
(PR 2); the set not cleared on a row change (PR 3); the
set kept on leaving two columns (PR 3); the set used in one column (PR 3); the slot kept across a
two → one column switch (PR 3); the top rule without its
on-screen test (PR 2); the previous V kept as a range (PR 2); the snap restored in the Two-Page
handler (PR 4).

## 6. Accepted behaviour (written down, not changed)

- **High zoom at the spine** (§4.5): from about 600 % on a 200 % display, with both columns on
  screen, prefetch is starved and rows render cold; about twice the one-column D2D commit on a
  row-straddle step. To be measured (§5.5) and accepted or not by the user.
- **Spine jump on mixed widths.** With `W > vp_w`, a wider page entering or leaving `visible()` moves
  the spine by the change in `H` (the one-column strip moves by half the change today, and only for
  over-wide pages).
- **L1 shrink at a two → one column switch** may evict a page still on screen under Custom zoom; it
  re-rasterises from L2 once. Fit modes change the scale, so old keys are stale anyway.
- **A vertical drag in the left column selects the right-column pages between** (page order, §4.11).
- **Background tab keeps up to 10 shown pages** in a two-column strip (CHANGELOG 1.6.0 says 5 for
  the strip); half-slot pages are about a quarter of a full-width page's bytes, and the 1 GiB
  budget bounds it.
- **A page's text can be built twice in two columns** (§4.10): a press while its request is in flight
  and the other page keeps the key wanted, or a zoom step that submits its P0 again. The first handle
  stays; the second is dropped.
- **A page can stay without prefetched text in two columns** (§4.10) when a text or drop message
  cannot be posted, or when its pixmap has left L1 before its drop is handled. A press builds it.
- **Restored tabs open single-page** (F2).
- **Gap press semantics** extend to the spine and the empty column (§4.11).

## 7. Delivery — four PRs

| PR | Contents | Reachable by users |
|---|---|---|
| 1 | `StripLayout` rows (§4.2) with a column count, one column identity; `ScheduleInput` sets (§4.5 types); `test_strip_layout_rows.cpp`; bit-identity probe. | No (no behaviour change) |
| 2 | Horizontal model (§4.3), `on_screen()` and the two-set split (§4.4), scheduling behaviour and retain margin (§4.5), `PageCache`/`DocumentView::set_l1_capacity`, the fit branch (§4.6), current page and pin (§4.7), search into view (§4.9), two-column paint; canvas state `strip_columns`; rig helper; `l1_capacity_for`. | No (rig only) |
| 3 | Text slot (§4.10), selection extent and press (§4.11), `wants_text_prefetch`. | No (rig only) |
| 4 | `TwoPageContinuous`, `effective_layout {kind, columns}`, menu state, handlers (§4.1), strip → strip carry and thumb-drag flags (§4.8), smoke rows, measurement gate §5.5, CHANGELOG, README. | **Yes** |

Each PR gets its own plan after the previous one merges (#55 practice). PR 1 and PR 2 carry the
risk; PR 4 is where the amended rulings become user-visible.

## 8. Amendments to earlier records

- **#55 spec U3 and §7.3**: mutual exclusion becomes the default (`TwoPageContinuous` off); the
  effective-layout table becomes §4.1's; "Choosing Continuous Scroll in a spread tab turns … the
  spread off" is replaced by §4.1's menu rule.
- **#55 spec §4.6 pin**: in two columns a horizontal input that takes the pinned page off screen
  ends the pin (§4.7).
- **#168 spec D9**: both axes clamped; nearest row, then nearest on-screen page by x (§4.11).
- **#98 spec §3.5**: the slot is row-wide in a two-column strip tab (§4.10).
- **CHANGELOG 1.6.0** background-tab sentence stays as the released record; the #167 entry states
  "up to 10" for a two-column strip tab.

## 9. Out of scope, follow-ups

- RTL pairing (file an issue with PR 4).
- Two-Page in the session (not requested).
- A smarter prefetch near the spine at high zoom, if the §5.5 measurement is not accepted (e.g. a
  row-pair P1 that admits one page over the byte budget, the #163 "over-budget slot" trade).
